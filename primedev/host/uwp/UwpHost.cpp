// Northstar UWP (AppContainer) host model.
//
// Host model: SINGLE PROCESS, IN-PROCESS INIT. The packaged UWP shell loads
// the in-package Northstar module and initialises Northstar in-process through
// the host entry points below. The desktop launch chain is not part of this
// build:
//
//   * wsockproxy (the wsock32.dll proxy) is excluded: it injects an external
//     Northstar.dll into the desktop game process, which an AppContainer may
//     not do (no CreateProcess, no arbitrary DLL injection/LoadLibraryEx of
//     external DLLs).
//   * primelauncher (NorthstarLauncher.exe) is excluded: it is the desktop
//     launcher that starts the game and loads Northstar.dll from disk.
//
// Modules are loaded from the package install location and every writable
// path lives under ApplicationData (LocalFolder/TemporaryFolder), so the host
// sets the storage root explicitly before any path is resolved.
//
// This file is only part of the UWP configuration: primedev/CMakeLists.txt
// adds it to the Northstar module when NORTHSTAR_UWP is enabled and defines
// NORTHSTAR_UWP_STORAGE_APPCONTAINER for that build.

// windows.h has to come first: config/profile.h derives the UWP/AppContainer
// detection from the Windows SDK API family macros that windows.h establishes.
#include <windows.h>

// config/profile.h owns the UWP/AppContainer detection: it defines
// NORTHSTAR_UWP_STORAGE_APPCONTAINER for the packaged build (either from the
// NORTHSTAR_UWP_APPCONTAINER compile definition or from the Windows SDK API
// family), so it has to be included before the guard below.
#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

#include "util/wininfo.h"

// Get declarations only from d3d11_device_provider.h (definitions are in d3d11_device_provider.cpp)
#define NORTHSTAR_D3D11_PROVIDER_IMPL
#include "materialsystem/d3d11_device_provider.h"

#include "materialsystem/graphics_backend.h"
#include "core/memoryguard.h"
#include "UwpStartupTrace.h"
#include "UwpRuntimePolicy.h"

#include <cstdio>
#include <filesystem>
#include <string>

// Using centralized memory guard types
using NS::MemoryGuard::GuardDecision;
using NS::MemoryGuard::InitialiseMemoryGuard;
using NS::MemoryGuard::IsLowAppLimit;
using NS::MemoryGuard::PressureLevel;
using NS::MemoryGuard::ToString;

// Defined in primedev/dllmain.cpp. C++ linkage; the module exports the
// undecorated name through primedev/Northstar.def.
bool InitialiseNorthstar();

// Exported ABI for the UWP shell (declare these in the shell to call them):
//
//   extern "C" __declspec(dllexport) bool NorthstarUwpHostBootstrapStorage();
//   extern "C" __declspec(dllexport) bool NorthstarUwpHostInitialise();
//
// NorthstarUwpHostInitialise() bootstraps the storage root and then performs
// the in-process InitialiseNorthstar() call, so it is the single entry point
// the shell needs.

namespace
{
	std::filesystem::path PathFromWinrtString(winrt::hstring value)
	{
		return std::filesystem::path(std::wstring(value.c_str(), value.size()));
	}

	std::filesystem::path GetUwpLocalFolderPath()
	{
		// ApplicationData::Current().LocalFolder() is the persistent, writable
		// location an AppContainer is guaranteed to have.
		return PathFromWinrtString(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path());
	}

	bool IsExecutableProtection(DWORD protection)
	{
		switch (protection & 0xff)
		{
		case PAGE_EXECUTE:
		case PAGE_EXECUTE_READ:
		case PAGE_EXECUTE_READWRITE:
		case PAGE_EXECUTE_WRITECOPY:
			return true;
		default:
			return false;
		}
	}

	bool CheckCodePage(void const* address, char const* name)
	{
		MEMORY_BASIC_INFORMATION info {};
		const SIZE_T queried = VirtualQuery(address, &info, sizeof(info));
		const bool executable = queried == sizeof(info) && info.State == MEM_COMMIT && IsExecutableProtection(info.Protect);
		char detail[320];
		std::snprintf(
			detail,
			sizeof(detail),
			"Code page: %s queried=%s state=0x%lX protect=0x%lX type=0x%lX executable=%s",
			name,
			queried == sizeof(info) ? "yes" : "no",
			static_cast<unsigned long>(info.State),
			static_cast<unsigned long>(info.Protect),
			static_cast<unsigned long>(info.Type),
			executable ? "yes" : "no");
		northstar::uwp::WriteStartupTrace(detail);
		return executable;
	}

	bool InitialiseNorthstarWithSeh()
	{
		__try
		{
			return InitialiseNorthstar();
		}
		__except (northstar::uwp::WriteExceptionTrace("InitialiseNorthstar/game hooks", GetExceptionInformation()))
		{
			return false;
		}
	}
} // namespace

extern "C" __declspec(dllexport) bool NorthstarUwpHostBootstrapStorage()
{
	northstar::uwp::WriteStartupTrace("Northstar: BootstrapStorage entered");
	// Point the Northstar profile at the AppContainer LocalFolder before
	// anything resolves a path, so no lookup can fall back to the desktop
	// profile prefix or to the process working directory.
	SetNorthstarStorageRoot(GetUwpLocalFolderPath());
	northstar::uwp::WriteStartupTrace("Northstar: storage root set");

	// DllMain records the module handle for the DLL build. When the host is
	// linked into the UWP shell instead, the shell's own module is the one
	// Northstar lives in, so use it as the module handle.
	if (!g_NorthstarModule)
		g_NorthstarModule = GetModuleHandleW(nullptr);

	return true;
}

extern "C" __declspec(dllexport) bool NorthstarUwpHostSetGameRoot(const wchar_t* root)
{
	if (!root)
		return false;
	SetNorthstarGameRoot(std::filesystem::path(root));
	return true;
}

extern "C" __declspec(dllexport) bool NorthstarUwpHostInitialise()
{
	northstar::uwp::WriteStartupTrace("Northstar: HostInitialise entered");
	if (!NorthstarUwpHostBootstrapStorage())
		return false;

	// Initialize centralized memory guard for UWP budget enforcement.
	northstar::uwp::WriteStartupTrace("Northstar: before memory guard");
	GuardDecision guardDecision = NS::MemoryGuard::InitialiseMemoryGuard();
	northstar::uwp::WriteStartupTrace("Northstar: after memory guard");
	spdlog::info(fmt::format(
		"Memory guard initialized: usage={} MB, limit={} MB, level={}, low_limit_warning={}",
		guardDecision.Usage / 1024 / 1024,
		guardDecision.EffectiveCeiling / 1024 / 1024,
		NS::MemoryGuard::ToString(guardDecision.Level),
		NS::MemoryGuard::IsLowAppLimit(guardDecision.EffectiveCeiling) ? "yes" : "no"));

	if (northstar::uwp::ShouldSafeAbortRuntime(guardDecision))
	{
		northstar::uwp::WriteStartupTrace("Northstar: memory guard safe-abort before game hooks");
		return false;
	}
	if (!CheckCodePage(reinterpret_cast<void const*>(&InitialiseNorthstar), "InitialiseNorthstar") ||
		!CheckCodePage(reinterpret_cast<void const*>(&NorthstarUwpHostInitialise), "NorthstarUwpHostInitialise"))
	{
		northstar::uwp::WriteStartupTrace("Northstar: UWP code-page permission check failed before MinHook");
		return false;
	}

	// In-process initialisation: the host and Northstar live in the same
	// process, so this is a direct call instead of a GetProcAddress dance
	// through an injected module.
	//
	// InitialiseNorthstar() returns true when it performed the initialisation
	// and false when Northstar was already initialised, so the return value
	// doubles as "this call started Northstar".
	northstar::uwp::WriteStartupTrace("Northstar: before InitialiseNorthstar/game hooks");
	const bool bStartedNorthstar = InitialiseNorthstarWithSeh();
	northstar::uwp::WriteStartupTrace("Northstar: after InitialiseNorthstar/game hooks");

	// The Squirrel managers are created by InitialiseNorthstar(), so the
	// NSCustomDXBuffer script functions can be registered now.
	//
	// The packaged build has no desktop material system to register them
	// from, so this is the only registration path there. The call is
	// idempotent.
	northstar::uwp::WriteStartupTrace("Northstar: before custom DX buffer registration");
	NSRegisterCustomDXBufferSquirrelFunctions();
	northstar::uwp::WriteStartupTrace("Northstar: after custom DX buffer registration");

	return bStartedNorthstar;
}

// Direct3D 11 host ABI.
//
// The shell owns the renderer, so the shell owns the Direct3D 11 device and
// its immediate context. Northstar does not create a device, does not
// fabricate one and does not release one: it only stores the pointers that
// the shell hands over and uses them for the material system.
//
// The functions are deliberately narrow: a device and a context can be set
// and cleared independently and nothing else is exposed.
//
// [Needs Verification] the exact ownership rules of the shell: the pointers
// have to stay valid for as long as they are published to Northstar, because
// Northstar never calls Release() on them.
#ifdef NORTHSTAR_D3D11_HOST_ABI

// Publishes the device and its immediate context as one coherent pair.
//
// This is the preferred entry point: it publishes both objects in a single
// step, so the provider never exposes an intermediate state.
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D11DeviceAndContext(ID3D11Device* device, ID3D11DeviceContext* context)
{
	NS::D3D11::SetDeviceAndContext(device, context);
	return true;
}

// Publishes the device on its own.
//
// The immediate context of the previous device is dropped, because it
// belongs to that device: until a matching context is published the
// provider stays in the fail-closed state.
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D11Device(ID3D11Device* device)
{
	NS::D3D11::SetDevice(device);
	return true;
}

// Publishes the immediate context on its own.
//
// The context is paired with the currently published device.
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D11DeviceContext(ID3D11DeviceContext* context)
{
	NS::D3D11::SetDeviceContext(context);
	return true;
}

// Drops the published pair. The device-bound resources of Northstar are
// released through the provider reset callback.
extern "C" __declspec(dllexport) void NorthstarUwpHostClearD3D11Device()
{
	NS::D3D11::ClearDevice();
}

extern "C" __declspec(dllexport) void NorthstarUwpHostClearD3D11DeviceContext()
{
	NS::D3D11::ClearDeviceContext();
}

// Applies the custom constant buffers and the texture overrides of a
// material to the device and the immediate context that the shell published.
//
// materialGlue is the CMaterialGlue_short material of the game. The call is
// a no-op when no device or no immediate context has been supplied.
extern "C" __declspec(dllexport) bool NorthstarUwpHostApplyCustomDXBufferBindings(void* materialGlue)
{
	return NSApplyCustomDXBufferBindingsToProvider(materialGlue);
}

// Registers the NSCustomDXBuffer script functions with the client Squirrel
// VM.
//
// NorthstarUwpHostInitialise() already does this, the explicit entry point
// exists for a host that initialises Northstar in a different order. The
// call is idempotent.
extern "C" __declspec(dllexport) bool NorthstarUwpHostRegisterCustomDXBufferFunctions()
{
	NSRegisterCustomDXBufferSquirrelFunctions();
	return true;
}

#endif // NORTHSTAR_D3D11_HOST_ABI

// Direct3D 12 host ABI (when D3D12 backend is enabled).
//
// The shell owns the renderer, so the shell owns the Direct3D 12 device and
// its command queue. Northstar creates a D3D11On12 device from the D3D12
// device for material system operations.
#if defined(NORTHSTAR_D3D12_HOST_ABI)

struct ID3D12Device;
struct ID3D12CommandQueue;

// Publishes the D3D12 device and command queue as one coherent pair.
//
// This is the preferred entry point for D3D12 backend: it publishes both
// objects in a single step, so the provider never exposes an intermediate
// state. Northstar internally creates a D3D11On12 device from the D3D12
// device for material system operations.
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D12Device(ID3D12Device* device, ID3D12CommandQueue* commandQueue)
{
	if (!device || !commandQueue)
		return false;

	// Use the graphics backend to create the D3D11On12 device
	return NS::Graphics::CreateBackendDevice(device, commandQueue);
}

// Drops the published D3D12 device. The device-bound resources of Northstar
// are released through the provider reset callback.
extern "C" __declspec(dllexport) void NorthstarUwpHostClearD3D12Device()
{
	NS::Graphics::ShutdownBackend();
}

#endif // NORTHSTAR_D3D12_HOST_ABI

#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER
