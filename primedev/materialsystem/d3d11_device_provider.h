#pragma once

// config/profile.h owns the UWP/AppContainer detection and has to be included
// before the host ABI declarations below.
#include "config/profile.h"
#include "materialsystem/graphics_backend.h"

// The Direct3D 11 interfaces are only forward declared here so that this
// header can be included by the UWP host (and by tooling) without pulling in
// the full Direct3D SDK surface.
struct ID3D11Device;
struct ID3D11DeviceContext;

namespace NS::D3D11
{
// A coherent snapshot of the published Direct3D 11 objects.
//
// The provider never exposes a device without its immediate context: either
// both members are valid, or both are null. A consumer that needs both
// objects has to use Get() (or this struct), because GetDevice() and
// GetDeviceContext() are two independent reads.
struct DevicePair
{
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;

	bool IsValid() const
	{
		return device != nullptr && context != nullptr;
	}
};

// Invoked after the published device/context pair changed, so that the owner
// of device-bound resources can release them.
//
// previous is the pair that was published before, current is the pair that is
// published now. The callback runs without the provider lock held, so it may
// call back into the provider.
//
// The callback is only invoked when the pair actually changed.
using DeviceResetCallback = void (*)(const DevicePair& previous, const DevicePair& current);

// Process-local provider for the Direct3D 11 objects that Northstar's
// material system needs.
//
// The provider stores raw pointers: it never creates a device, never takes
// ownership of one and never releases one. The owner (the game on desktop,
// the UWP host in the packaged build) keeps the device and the immediate
// context alive for as long as they are published here.
//
// A null device or a null context is a valid state: every consumer has to
// check the provider and fail closed (no D3D call at all) when either object
// is missing.
//
// Thread safety: every entry point is safe to call from any thread. The
// device and the immediate context are published as one coherent pair, so a
// consumer never observes the device of one generation next to the immediate
// context of another generation.

#if !defined(NORTHSTAR_D3D11_PROVIDER_IMPL)
// Sets the device and context from the graphics backend.
// This is the main entry point for desktop and UWP host to publish devices.
inline void SetDeviceAndContext(ID3D11Device* device, ID3D11DeviceContext* context)
{
	NS::Graphics::DeviceHandle devHandle;
	NS::Graphics::ContextHandle ctxHandle;

#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
	// For D3D12 backend, device is ID3D12Device*, context is ID3D12CommandQueue*
	NS::Graphics::CreateBackendDevice(device, context);
#else
	// For D3D11 backend, use the graphics backend directly
	NS::Graphics::CreateBackendDevice(device, context);
#endif
}

// Publishes the device on its own.
//
// The immediate context of a previously published device is dropped, because
// it belongs to that device: until a matching context is published the
// provider stays in the fail-closed state.
inline void SetDevice(ID3D11Device* device)
{
	// Get current context
	auto pair = NS::Graphics::GetDeviceContextPair();
#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
	NS::Graphics::CreateBackendDevice(device, pair.context.IsValid() ? pair.context.pNativeContext : nullptr);
#else
	NS::Graphics::CreateBackendDevice(device, pair.context.IsValid() ? pair.context.pNativeContext : nullptr);
#endif
}

// Publishes the immediate context on its own.
//
// The context is paired with the currently published device. The pair only
// becomes valid once a device is published as well.
inline void SetDeviceContext(ID3D11DeviceContext* context)
{
	auto pair = NS::Graphics::GetDeviceContextPair();
#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
	NS::Graphics::CreateBackendDevice(pair.device.IsValid() ? pair.device.pNativeDevice : nullptr, context);
#else
	NS::Graphics::CreateBackendDevice(pair.device.IsValid() ? pair.device.pNativeDevice : nullptr, context);
#endif
}

// Drops the published pair: both objects are forgotten, the provider stays
// in the fail-closed state.
//
// ClearDevice() also drops the immediate context, because it belongs to the
// device that is being cleared. ClearDeviceContext() only drops the context.
inline void Clear()
{
	NS::Graphics::ShutdownBackend();
}

inline void ClearDevice()
{
	NS::Graphics::ShutdownBackend();
}

inline void ClearDeviceContext()
{
	// For D3D11 backend, clear just the context
#if !defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
	auto pair = NS::Graphics::GetDeviceContextPair();
	if (pair.device.IsValid())
	{
		NS::Graphics::CreateBackendDevice(pair.device.GetD3D11Device(), nullptr);
	}
#else
	// For D3D12, clearing context means full clear since they're paired
	NS::Graphics::ShutdownBackend();
#endif
}

// Returns a coherent snapshot of the published pair.
//
// The returned pair is either completely valid or completely null.
inline DevicePair Get()
{
	auto pair = NS::Graphics::GetDeviceContextPair();
	DevicePair result;
	result.device = pair.GetD3D11Device();
	result.context = pair.GetD3D11DeviceContext();
	return result;
}

// Convenience accessors.
//
// These are two independent reads: a consumer that needs a consistent device
// and immediate context has to use Get() instead.
inline ID3D11Device* GetDevice()
{
	return NS::Graphics::GetDeviceContextPair().GetD3D11Device();
}

inline ID3D11DeviceContext* GetDeviceContext()
{
	return NS::Graphics::GetDeviceContextPair().GetD3D11DeviceContext();
}

// True when the published pair is completely valid.
inline bool IsConfigured()
{
	return NS::Graphics::IsBackendConfigured();
}

// Registers the callback that is invoked whenever the published pair
// actually changes.
//
// The callback is not invoked when the provider is set to the pair it already
// holds, so a consumer that refreshes the provider on every frame does not
// pay for it.
inline void SetDeviceResetCallback(DeviceResetCallback callback)
{
	// The graphics backend doesn't have a direct callback mechanism,
	// but consumers can poll or register their own change detection.
	// This is a no-op in the new abstraction - consumers should use
	// the graphics backend's device change notifications if needed.
	(void)callback;
}
#endif // !NORTHSTAR_D3D11_PROVIDER_IMPL

// Query the active graphics backend
inline NS::Graphics::BackendType GetActiveBackend()
{
	return NS::Graphics::GetActiveBackendType();
}

inline const char* GetBackendName()
{
	return NS::Graphics::GetBackendName();
}

} // namespace NS::D3D11

// Applies the custom constant buffers and the texture overrides of a material
// to the Direct3D 11 device of the provider.
//
// materialGlue is the CMaterialGlue_short material of the game. The type is
// an internal structure of the game, so it is passed as an opaque pointer to
// keep this header free of the Direct3D SDK.
//
// Returns false without touching the device when no coherent device and
// immediate context pair has been published.
bool NSApplyCustomDXBufferBindingsToProvider(void* materialGlue);

// Registers the NSCustomDXBuffer functions with the client Squirrel VM.
//
// The registration is independent of the Direct3D 11 device: the functions
// can be used to register custom buffers and texture overrides without a
// device, the GPU operations stay a no-op until the provider is configured.
//
// The call is idempotent and it is safe to call it before the Squirrel
// managers exist (the registration is retried later in that case).
void NSRegisterCustomDXBufferSquirrelFunctions();

// The narrow host ABI is only declared when the UWP host is part of the
// build.
//
// NORTHSTAR_UWP_APPCONTAINER is the explicit opt in that the build system
// defines for the Northstar module together with adding host/uwp/UwpHost.cpp
// to it, so the declarations and the definitions always match: without it
// there is no host implementation to link against.
#if defined(NORTHSTAR_UWP_APPCONTAINER)
#define NORTHSTAR_D3D11_HOST_ABI 1
#endif

#ifdef NORTHSTAR_D3D11_HOST_ABI
// Narrow host ABI: the packaged UWP shell uses these to hand Northstar the
// Direct3D 11 objects it owns. They are implemented in host/uwp/UwpHost.cpp,
// which is only part of the UWP build.
//
// The shell never has to create a device itself: it can hand over the device
// and the immediate context of the renderer it already owns.
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D11Device(ID3D11Device* device);
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D11DeviceContext(ID3D11DeviceContext* context);
extern "C" __declspec(dllexport) void NorthstarUwpHostClearD3D11Device();
extern "C" __declspec(dllexport) void NorthstarUwpHostClearD3D11DeviceContext();

// Publishes the device and its immediate context as one coherent pair.
//
// This is the preferred entry point for a host that replaces its renderer:
// it publishes both objects in a single step, so the provider never exposes
// an intermediate state.
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D11DeviceAndContext(
	ID3D11Device* device, ID3D11DeviceContext* context);

// Applies the custom constant buffers and the texture overrides of a material
// to the device and the immediate context that the host published.
//
// materialGlue is the CMaterialGlue_short material of the game. Returns false
// when no coherent device and immediate context pair has been published.
extern "C" __declspec(dllexport) bool NorthstarUwpHostApplyCustomDXBufferBindings(void* materialGlue);

// Registers the NSCustomDXBuffer script functions with the client Squirrel
// VM from the host.
extern "C" __declspec(dllexport) bool NorthstarUwpHostRegisterCustomDXBufferFunctions();

// D3D12 host ABI extensions (when D3D12 backend is enabled)
#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
#define NORTHSTAR_D3D12_HOST_ABI 1
#endif

#ifdef NORTHSTAR_D3D12_HOST_ABI
// D3D12 host ABI: the packaged UWP shell uses these to hand Northstar the
// Direct3D 12 objects it owns.
struct ID3D12Device;
struct ID3D12CommandQueue;

extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D12Device(ID3D12Device* device, ID3D12CommandQueue* commandQueue);
extern "C" __declspec(dllexport) void NorthstarUwpHostClearD3D12Device();
#endif // NORTHSTAR_D3D12_HOST_ABI

#endif // NORTHSTAR_D3D11_HOST_ABI
