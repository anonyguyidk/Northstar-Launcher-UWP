#include <atomic>
// windows.h has to come first: config/profile.h derives the UWP/AppContainer
// detection from the Windows SDK API family macros that windows.h establishes.
#include <windows.h>
#include <d3d11.h>
#include <map>
#include <mutex>
#include <winternl.h>
#include <cctype>
#include <string>
#include <cstdint>
#include "core/filesystem/rpakfilesystem.h"
#include "cmaterialglue.h"
// Get declarations only from d3d11_device_provider.h (definitions are in d3d11_device_provider.cpp)
#define NORTHSTAR_D3D11_PROVIDER_IMPL
#include "materialsystem/d3d11_device_provider.h"
#include "materialsystem/graphics_backend.h"

struct Ns_Constant_Buffer
{
	float data[320];
};

struct MaterialTextureMappings
{

	std::array<uint64_t, 60> slots;
};

AUTOHOOK_INIT()

static Ns_Constant_Buffer NSCustomDXBuffer;
static std::mutex NSCustomDXBufferMutex;

// ===== BEGIN constant buffer lifetime (self contained for the mock tests) =====

// Owns the constant buffer that is bound to the pixel shader.
//
// The buffer belongs to the device it was created on, so it is tracked
// together with that device.
//
// Ownership: the buffer is created through ID3D11Device::CreateBuffer, so
// this code owns one reference on it and has to release it. Every release
// path clears the pointer first, so a buffer can never be released twice.
//
// Threading:
//   * Mutex guards every field below.
//   * The owner thread (the thread that binds materials) holds Mutex for
//     the whole time it maps and binds the buffer. A provider reset
//     therefore cannot release the buffer while it is in use.
//   * The provider reset callback may run on a foreign thread. It only
//     touches the buffer while it holds Mutex, so it can never race with
//     the owner thread.
//
// Note on D3D11 reference counting: the buffer can still be bound to an
// immediate context when it is released here. D3D11 takes its own reference
// for the binding, so releasing our reference only drops our ownership; the
// buffer is destroyed once the binding is replaced or the context is gone.
// Releasing our reference is still the correct thing to do: not releasing it
// would leak it for the lifetime of the device.
class NsConstantBufferState
{
public:
	// Guards every field below.
	std::mutex Mutex;

	// The buffer that is currently in use and the device it belongs to.
	ID3D11Buffer* Buffer = nullptr;
	ID3D11Device* Device = nullptr;

	// Releases the current buffer.
	//
	// The caller has to hold Mutex.
	void ReleaseBufferLocked()
	{
		if (!Buffer)
		{
			Device = nullptr;
			return;
		}

		ID3D11Buffer* pOld = Buffer;

		// The pointer is cleared before the release, so the buffer can never
		// be released twice.
		Buffer = nullptr;
		Device = nullptr;

		pOld->Release();
	}

	// Releases the buffer when it belongs to a device that is no longer the
	// published one.
	//
	// Called from the provider reset callback, possibly on a foreign
	// thread. Holding Mutex makes it safe: the owner thread cannot be
	// inside a Map or a bind at the same time.
	//
	// newDevice is the device that is published after the change. A null
	// newDevice means that the provider was cleared, so every buffer is
	// stale.
	//
	// A buffer that belongs to newDevice stays valid: the buffer is bound
	// to a device, not to an immediate context, so replacing only the
	// context does not invalidate it.
	void MarkStale(ID3D11Device* newDevice)
	{
		std::lock_guard<std::mutex> lock(Mutex);

		if (!Buffer)
			return;

		// The buffer still belongs to the published device.
		if (Device == newDevice)
			return;

		ReleaseBufferLocked();
	}

	// Releases the current buffer and creates a new one on the device.
	//
	// The caller has to hold Mutex.
	bool Recreate(ID3D11Device* device, const D3D11_BUFFER_DESC& desc)
	{
		ReleaseBufferLocked();

		ID3D11Buffer* pNew = nullptr;
		if (HRESULT res = device->CreateBuffer(&desc, 0, &pNew); !SUCCEEDED(res))
			return false;

		Buffer = pNew;
		Device = device;
		return true;
	}
};
// ===== END constant buffer lifetime =====

// map to later on associate guid > buffer
static std::map<uint64_t, Ns_Constant_Buffer> NSCustomBuffersPerMaterial = {};
static std::map<uint64_t, MaterialTextureMappings> NSMaterialTextureSlotBindings = {};
static std::unordered_set<uint64_t> NSRegisteredCustomBufferMaterials = {};
static std::unordered_set<uint64_t> NSRegisteredTextureOverrides = {};

// The constant buffer state of this file.
static NsConstantBufferState g_NorthstarConstantBuffer;

// Releases the constant buffer when the provider publishes a different
// device or clears the published pair.
//
// The buffer belongs to the device it was created on, so it has to be
// released when that device is no longer published.
//
// This callback runs on the thread that changed the provider, which is the
// render thread for the desktop refresh and the host thread for the UWP
// host ABI.
//
// The release itself is guarded by the mutex of the buffer state, so it
// cannot happen while the owner thread maps or binds the buffer.
static void NSOnGraphicsProviderReset(ID3D11Device* previousDevice, ID3D11Device* currentDevice)
{
	// The provider only notifies when the published device changed.
	if (currentDevice == previousDevice)
		return;

	// The buffer belongs to a device: it is only stale when that device is
	// no longer the published one. currentDevice is null when the provider
	// was cleared, which stales every buffer.
	g_NorthstarConstantBuffer.MarkStale(currentDevice);
}

// Device change tracking for the new graphics backend
static ID3D11Device* g_lastKnownDevice = nullptr;

static void NSRefreshGraphicsProviderAndCheckReset()
{
	// Get current device from graphics backend
	auto pair = NS::Graphics::GetDeviceContextPair();
	ID3D11Device* currentDevice = pair.GetD3D11Device();

	// Check if device changed
	if (currentDevice != g_lastKnownDevice)
	{
		NSOnGraphicsProviderReset(g_lastKnownDevice, currentDevice);
		g_lastKnownDevice = currentDevice;
	}
}

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
// Desktop only: the device and the immediate context of the material system
// are read out of the materialsystem_dx11.dll globals.
//
// The globals are filled in by the material system during its own
// initialisation, which happens after the module has been loaded, so they are
// re-read every time the provider is refreshed instead of only once at load
// time.
static ID3D11DeviceContext** g_pDesktopDeviceContext = nullptr;
static ID3D11Device** g_pDesktopDevice = nullptr;

static void NSRefreshD3D11ProviderFromDesktopModule()
{
	// The provider mirrors the globals of the material system exactly: a
	// null global means "no device yet" (or "the device is gone"), so the
	// provider is cleared as well and every consumer fails closed.
	//
	// The device and its immediate context are published as one pair, so a
	// consumer never sees the device of one generation next to the
	// immediate context of another one.
	NS::D3D11::SetDeviceAndContext(
		g_pDesktopDevice ? *g_pDesktopDevice : nullptr, g_pDesktopDeviceContext ? *g_pDesktopDeviceContext : nullptr);
}
#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER

// Applies the custom constant buffer and the texture overrides of a material
// to the D3D11 device.
//
// Every D3D11 call goes through the process-local provider: when no device or
// no immediate context has been supplied (the packaged build before the host
// hands one over, or the desktop build before the material system created
// its device) this does nothing at all instead of dereferencing a null
// pointer.
bool NSApplyCustomDXBufferBindingsToProvider(void* materialGlue)
{
	CMaterialGlue_short* internal_logic_material = reinterpret_cast<CMaterialGlue_short*>(materialGlue);
	if (!internal_logic_material)
		return false;

	// Check for device change and handle buffer invalidation
	NSRefreshGraphicsProviderAndCheckReset();

	// The device and the immediate context are taken as one coherent
	// snapshot: a consumer never sees the device of one generation next to
	// the immediate context of another one.
	auto devicePair = NS::Graphics::GetDeviceContextPair();

	// Fail closed: without a complete device and immediate context pair
	// there is nothing to bind anything to.
	if (!devicePair.IsValid())
		return false;

	ID3D11Device* device = devicePair.GetD3D11Device();
	ID3D11DeviceContext* deviceContext = devicePair.GetD3D11DeviceContext();

	// bind textures to slots if existing
	if (NSMaterialTextureSlotBindings.contains(internal_logic_material->guid))
	{

		auto& mappings = NSMaterialTextureSlotBindings[internal_logic_material->guid];

		for (size_t slot = 0; slot < mappings.slots.size(); ++slot)
		{
			uint64_t textureGUID = mappings.slots[slot];

			if (textureGUID == 0)
				continue;

			// The rpak interface is not available before the engine has been
			// loaded: without it the asset lookup would crash.
			if (!g_pakLoadApi)
				break;

			__int64 texturePointer = g_pakLoadApi->GetAssetByHash(textureGUID);
			if (!texturePointer)
				continue;

			RpakTextureHeader* TextureHeader = (RpakTextureHeader*)texturePointer;
			ID3D11ShaderResourceView* TextureSRV = TextureHeader->shaderResourceView;

			if (!TextureSRV)
				continue;

			deviceContext->PSSetShaderResources(slot, 1, &TextureSRV);
		}
	}

	// bind custom buffer when flag is 0x04089901 in rpak mat
	if (NSRegisteredCustomBufferMaterials.contains(internal_logic_material->guid))
	{

		D3D11_BUFFER_DESC desc {};
		desc.ByteWidth = sizeof(Ns_Constant_Buffer);
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		desc.StructureByteStride = 0;
		desc.MiscFlags = 0;

		// The buffer is used under the state mutex, so a provider reset
		// cannot pull it away while it is mapped or bound.
		std::lock_guard<std::mutex> bufferLock(g_NorthstarConstantBuffer.Mutex);

		// The buffer belongs to the device it was created on. When the
		// published device differs, the old buffer is released exactly once
		// before the new one is created.
		if (!g_NorthstarConstantBuffer.Buffer || g_NorthstarConstantBuffer.Device != device)
		{
			if (!g_NorthstarConstantBuffer.Recreate(device, desc))
			{
				spdlog::error("Failed to create buffer");
				return false;
			}
		}

		ID3D11Buffer* resource = g_NorthstarConstantBuffer.Buffer;

		D3D11_MAPPED_SUBRESOURCE mappedSubResource;
		if (!SUCCEEDED(deviceContext->Map(resource, 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedSubResource)))
		{
			spdlog::error("failed to map data");
			return false;
		}

		auto pData = (Ns_Constant_Buffer*)mappedSubResource.pData;

		std::lock_guard<std::mutex> lock(NSCustomDXBufferMutex);

		memcpy(pData, &NSCustomBuffersPerMaterial[internal_logic_material->guid], sizeof(Ns_Constant_Buffer));

		deviceContext->Unmap(resource, 0);
		deviceContext->PSSetConstantBuffers(4, 1, &resource);
	}
	return true;
}

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
// Desktop only: the material system of the game is patched in place, which
// needs the module and its offsets.
//
// The packaged build does not load a desktop materialsystem_dx11.dll at all,
// so neither the hook nor the offset harvesting exist there.
AUTOHOOK(SUB_511D0, materialsystem_dx11.dll + 0x511D0, __int64, __fastcall, (__int64 a1, __int64 a2, __int64 a3, CMaterialGlue_short* a4))
{
	CMaterialGlue_short* internal_logic_material = a4;

	int64_t subResult = SUB_511D0(a1, a2, a3, internal_logic_material);

	// The material system fills its device globals during its own
	// initialisation, so the provider is refreshed before it is used.
	NSRefreshD3D11ProviderFromDesktopModule();

	NSApplyCustomDXBufferBindingsToProvider(internal_logic_material);

	return subResult;
}
#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER

bool isValidMaterialGUID(const std::string& str)
{
	// Must start with "0x" or "0X"
	if (str.size() != 18 || str[0] != '0' || (str[1] != 'x' && str[1] != 'X'))
		return false;

	// Must contain exactly 16 hex digits after 0x
	for (size_t i = 2; i < str.size(); ++i)
	{
		if (!std::isxdigit(static_cast<unsigned char>(str[i])))
			return false;
	}

	return true;
}

SQRESULT NSRegisterCustomDXBufferForGUID(HSQUIRRELVM sqvm)
{

	auto rPakMaterialGUIDString = (g_pSquirrel[ScriptContext::CLIENT]->getstring(sqvm, 1));
	uint64_t rPakMaterialGUID = std::stoull(rPakMaterialGUIDString, nullptr, 16);

	__int64 AssetFromGUID = g_pakLoadApi->GetAssetByHash(rPakMaterialGUID);

	if (!AssetFromGUID)
	{
		g_pSquirrel[ScriptContext::CLIENT]->raiseerror(
			sqvm, fmt::format("Asset with GUID {} Doesnt Exist", rPakMaterialGUIDString).c_str());
		return SQRESULT_ERROR;
	}

	// we need to add 16 to the pointer, matglueshort is matglue without the first 16 bytes. GetAssetByHash returns a pointer to the full
	auto* base = reinterpret_cast<uint8_t*>(AssetFromGUID);
	auto* GUIDMaterialGlue_short = reinterpret_cast<CMaterialGlue_short*>(base + 16);

	if (!NSRegisteredCustomBufferMaterials.contains(GUIDMaterialGlue_short->guid))
	{
		NS::log::SCRIPT_CL->info("Registered GUID: {} to use the NSCustomDXBuffer system", GUIDMaterialGlue_short->guid);

		NSRegisteredCustomBufferMaterials.insert(GUIDMaterialGlue_short->guid);
	}
	else
	{
		NS::log::SCRIPT_CL->warn(
			"Attempted to register GUID: {} to the NSCustomDXBuffer system, GUID was already registered", GUIDMaterialGlue_short->guid);
	}
	return SQRESULT_NULL;
}

SQRESULT NSDeregisterCustomDXBufferForGUID(HSQUIRRELVM sqvm)
{

	auto rPakMaterialGUIDString = (g_pSquirrel[ScriptContext::CLIENT]->getstring(sqvm, 1));
	uint64_t rPakMaterialGUID = std::stoull(rPakMaterialGUIDString, nullptr, 16);

	__int64 AssetFromGUID = g_pakLoadApi->GetAssetByHash(rPakMaterialGUID);

	if (!AssetFromGUID)
	{
		g_pSquirrel[ScriptContext::CLIENT]->raiseerror(
			sqvm, fmt::format("Asset with GUID {} Doesnt Exist", rPakMaterialGUIDString).c_str());
		return SQRESULT_ERROR;
	}

	// we need to add 16 to the pointer, matglueshort is matglue without the first 16 bytes. GetAssetByHash returns a pointer to the full
	auto* base = reinterpret_cast<uint8_t*>(AssetFromGUID);
	auto* GUIDMaterialGlue_short = reinterpret_cast<CMaterialGlue_short*>(base + 16);

	if (NSRegisteredCustomBufferMaterials.contains(GUIDMaterialGlue_short->guid))
	{
		NS::log::SCRIPT_CL->info("Deregistered GUID: {} from the NSCustomDXBuffer system", GUIDMaterialGlue_short->guid);

		NSRegisteredCustomBufferMaterials.erase(GUIDMaterialGlue_short->guid);
	}
	else
	{
		NS::log::SCRIPT_CL->warn(
			"Attempted to deregister GUID: {} from the NSCustomDXBuffer system, GUID was not registered", GUIDMaterialGlue_short->guid);
	}
	return SQRESULT_NULL;
}

SQRESULT NSUpdateCustomDXBufferForGUID(HSQUIRRELVM sqvm)
{

	// get the guid as a string to later conv
	auto rPakMaterialGUIDString = (g_pSquirrel[ScriptContext::CLIENT]->getstring(sqvm, 1));

	std::vector<float> NSCustomBufferVector;
	SQArray* NSCustomBufferDataArray = sqvm->_stackOfCurrentFunction[2]._VAL.asArray;

	for (int vIdx = 0; vIdx < NSCustomBufferDataArray->_usedSlots; ++vIdx)
	{
		if (NSCustomBufferDataArray->_values[vIdx]._Type == OT_FLOAT)
		{
			NSCustomBufferVector.push_back(NSCustomBufferDataArray->_values[vIdx]._VAL.asFloat);
		}
	}

	const std::string& guidString = rPakMaterialGUIDString;

	if (!isValidMaterialGUID(guidString))
	{
		g_pSquirrel[ScriptContext::CLIENT]->raiseerror(
			sqvm, fmt::format("Malformed Material GUID", (NSCustomBufferDataArray->_usedSlots) * 4, sizeof(Ns_Constant_Buffer)).c_str());
		return SQRESULT_ERROR;
	}

	uint64_t rPakMaterialGUID = std::stoull(rPakMaterialGUIDString, nullptr, 16);

	std::lock_guard<std::mutex> lock(NSCustomDXBufferMutex);

	if ((NSCustomBufferDataArray->_usedSlots) * 4 > sizeof(Ns_Constant_Buffer))
	{
		g_pSquirrel[ScriptContext::CLIENT]->raiseerror(
			sqvm,
			fmt::format(
				"Size of Squirrel array exceeds NSCustomDXBuffer size\n\nSquirrel "
				"array in bytes: {}\nNSCustomDXBuffer in bytes: {}",
				(NSCustomBufferDataArray->_usedSlots) * 4,
				sizeof(Ns_Constant_Buffer))
				.c_str());
		return SQRESULT_ERROR;
	}
	for (int vIdx = 0; vIdx < NSCustomBufferVector.size(); ++vIdx)
	{
		// assign buffer to the map using the guid as key
		NSCustomBuffersPerMaterial[rPakMaterialGUID].data[vIdx] = NSCustomBufferVector.at(vIdx);
	}
	return SQRESULT_NULL;
}

SQRESULT NSBindTextureToMaterial(HSQUIRRELVM sqvm)
{

	auto rPakMaterialGUIDString = (g_pSquirrel[ScriptContext::CLIENT]->getstring(sqvm, 1));
	auto rPakTextureGUIDString = (g_pSquirrel[ScriptContext::CLIENT]->getstring(sqvm, 2));
	auto rPakShaderSlotBindingInt = (g_pSquirrel[ScriptContext::CLIENT]->getinteger(sqvm, 3));

	uint64_t rPakMaterialGUID = std::stoull(rPakMaterialGUIDString, nullptr, 16);
	__int64 MatAssetFromGUID = g_pakLoadApi->GetAssetByHash(rPakMaterialGUID);

	if (rPakShaderSlotBindingInt > 60)
	{
		g_pSquirrel[ScriptContext::CLIENT]->raiseerror(sqvm, fmt::format("TextureOverrides only support 30 custom bindings").c_str());
		return SQRESULT_ERROR;
	}

	if (!MatAssetFromGUID)
	{
		g_pSquirrel[ScriptContext::CLIENT]->raiseerror(
			sqvm, fmt::format("Material with GUID {} Doesnt Exist", rPakMaterialGUIDString).c_str());
		return SQRESULT_ERROR;
	}

	auto* base = reinterpret_cast<uint8_t*>(MatAssetFromGUID);
	auto* GUIDMaterialGlue_short = reinterpret_cast<CMaterialGlue_short*>(base + 16);

	if (!rPakTextureGUIDString == 0)
	{
		uint64_t rPakTextureGUID = std::stoull(rPakTextureGUIDString, nullptr, 16);
		__int64 TexAssetFromGUID = g_pakLoadApi->GetAssetByHash(rPakTextureGUID);

		if (!TexAssetFromGUID)
		{
			g_pSquirrel[ScriptContext::CLIENT]->raiseerror(
				sqvm, fmt::format("Texture with GUID {} Doesnt Exist", rPakTextureGUIDString).c_str());
			return SQRESULT_ERROR;
		}
		NSMaterialTextureSlotBindings[GUIDMaterialGlue_short->guid].slots[rPakShaderSlotBindingInt] = rPakTextureGUID;
	}
	else
		NSMaterialTextureSlotBindings[GUIDMaterialGlue_short->guid].slots[rPakShaderSlotBindingInt] = 0;

	return SQRESULT_NULL;
}

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
// Desktop only: the material system hook is dispatched here and the device
// globals of the module are handed to the provider.
//
// The packaged build neither registers nor dispatches this hook and does not
// read any offset of a desktop materialsystem_dx11.dll.
ON_DLL_LOAD_CLIENT("materialsystem_dx11.dll", SUB_511D0, (CModule module))
{
	AUTOHOOK_DISPATCH_MODULE(materialsystem_dx11.dll)

	g_pDesktopDeviceContext = module.Offset(0x14E8DD8).RCast<ID3D11DeviceContext**>();
	g_pDesktopDevice = module.Offset(0x14E8DD0).RCast<ID3D11Device**>();

	// The globals can still be null at this point, the material system
	// creates its device later on.
	NSRefreshD3D11ProviderFromDesktopModule();

	NSRegisterCustomDXBufferSquirrelFunctions();
}
#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER

// Registers the NSCustomDXBuffer functions with the client Squirrel VM.
//
// The registration does not depend on the desktop material system: the
// packaged build keeps the buffer registration usable, while the GPU
// operations stay a no-op until the host supplies a device and an immediate
// context.
void NSRegisterCustomDXBufferSquirrelFunctions()
{
	// The registration can be reached from the host ABI and from the DLL
	// load callbacks at the same time, so the guard is protected by a
	// mutex. Without it both paths could register the functions twice.
	static std::mutex registrationMutex;
	static bool bRegistered = false;

	std::lock_guard<std::mutex> lock(registrationMutex);

	if (bRegistered)
		return;

	SquirrelManager* clientSquirrel = g_pSquirrel[ScriptContext::CLIENT];
	if (!clientSquirrel)
	{
		// The Squirrel managers do not exist yet: try again later.
		return;
	}

	bRegistered = true;

	clientSquirrel->AddFuncRegistration(
		"void",
		"NSUpdateCustomDXBufferForGUID",
		"string rPakMaterialGUID array NSCustomBufferPerMaterialData",
		"",
		NSUpdateCustomDXBufferForGUID);

	clientSquirrel->AddFuncRegistration(
		"void", "NSRegisterCustomDXBufferForGUID", "string rPakMaterialGUID", "", NSRegisterCustomDXBufferForGUID);

	clientSquirrel->AddFuncRegistration(
		"void", "NSDeregisterCustomDXBufferForGUID", "string rPakMaterialGUID", "", NSDeregisterCustomDXBufferForGUID);

	clientSquirrel->AddFuncRegistration(
		"void",
		"NSBindTextureToMaterial",
		"string rPakMaterialGUID string rPakTextureGUID int shaderBindingSlot",
		"",
		NSBindTextureToMaterial);
}

// Registers the NSCustomDXBuffer functions with the client Squirrel VM when
// the client module is loaded.
//
// On desktop this is the fallback for the registration in the material
// system callback (the material system can be loaded before the Squirrel
// managers exist). In the packaged build it is the regular path, because
// there is no desktop material system to hook into.
//
// The registration is idempotent, so it does not matter which of the two
// paths runs first. The host can also call
// NSRegisterCustomDXBufferSquirrelFunctions() directly through the UWP host
// ABI.
ON_DLL_LOAD_CLIENT_RELIESON("client.dll", NSCustomDXBufferSquirrel, ClientSquirrel, (CModule module))
{
	NSRegisterCustomDXBufferSquirrelFunctions();
}

// Registers the provider reset callback, so that the constant buffer is
// released when the published device changes.
//
// The callback is registered once, the provider keeps a single callback
// slot.
namespace
{
	struct NSGraphicsResetCallbackRegistrar
	{
		NSGraphicsResetCallbackRegistrar()
		{
			// Initialize the last known device
			auto pair = NS::Graphics::GetDeviceContextPair();
			g_lastKnownDevice = pair.GetD3D11Device();
		}
	};

	NSGraphicsResetCallbackRegistrar g_NSGraphicsResetCallbackRegistrar;
} // namespace
