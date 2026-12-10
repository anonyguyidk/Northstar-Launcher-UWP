#include "materialsystem/graphics_backend.h"

#include <d3d11.h>
#include <mutex>

#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
#include <d3d12.h>
#include <d3d11on12.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#endif

namespace NS::Graphics
{
namespace
{
    // Backend state
    DeviceHandle g_deviceHandle;
    ContextHandle g_contextHandle;
    std::mutex g_backendMutex;
    bool g_backendInitialized = false;

#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
    // D3D12-specific state
    ComPtr<ID3D12Device> g_d3d12Device;
    ComPtr<ID3D11On12Device> g_d3d11On12Device;
    ComPtr<ID3D11DeviceContext> g_d3d11On12Context;
    ComPtr<ID3D12CommandQueue> g_d3d12CommandQueue;
#endif
} // namespace

bool InitializeBackend()
{
    std::lock_guard<std::mutex> lock(g_backendMutex);

    if (g_backendInitialized)
        return true;

#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
    // For D3D12 backend, we don't initialize here - device creation happens
    // when the host/game provides a D3D12 device via CreateBackendDevice
#else
    // D3D11 backend: nothing to initialize globally
#endif

    g_backendInitialized = true;
    return true;
}

void ShutdownBackend()
{
    std::lock_guard<std::mutex> lock(g_backendMutex);

    ReleaseBackendDevice();

    g_backendInitialized = false;
}

bool CreateBackendDevice(void* pNativeDevice, void* pNativeContext)
{
    std::lock_guard<std::mutex> lock(g_backendMutex);

    if (!g_backendInitialized)
        InitializeBackend();

    ReleaseBackendDevice(); // Clean up any existing

#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
    // D3D12 backend: pNativeDevice is ID3D12Device*, pNativeContext is ID3D12CommandQueue*
    ID3D12Device* d3d12Device = static_cast<ID3D12Device*>(pNativeDevice);
    ID3D12CommandQueue* d3d12CommandQueue = static_cast<ID3D12CommandQueue*>(pNativeContext);

    if (!d3d12Device || !d3d12CommandQueue)
        return false;

    // Create D3D11On12 device
    ID3D11Device* d3d11On12Device = nullptr;
    ID3D11DeviceContext* d3d11On12Context = nullptr;

    HRESULT hr = D3D11On12CreateDevice(
        d3d12Device,
        0, // Flags
        nullptr, // pFeatureLevels
        0, // FeatureLevels
        reinterpret_cast<IUnknown**>(&d3d12CommandQueue), // ppCommandQueues
        1, // NumCommandQueues
        0, // NodeMask
        &d3d11On12Device,
        &d3d11On12Context,
        nullptr // pChosenFeatureLevel
    );

    if (FAILED(hr) || !d3d11On12Device || !d3d11On12Context)
    {
        if (d3d11On12Device) d3d11On12Device->Release();
        if (d3d11On12Context) d3d11On12Context->Release();
        return false;
    }

    // Store D3D12 objects
    g_d3d12Device = d3d12Device;
    g_d3d12CommandQueue = d3d12CommandQueue;
    g_d3d11On12Device = d3d11On12Device;
    g_d3d11On12Context = d3d11On12Context;

    // Store in device handle
    g_deviceHandle.pNativeDevice = d3d12Device;
    g_deviceHandle.pD3D11On12Device = d3d11On12Device;
    g_deviceHandle.pD3D11On12Context = d3d11On12Context;
    g_contextHandle.pNativeContext = nullptr; // Not used in D3D12 backend

#else
    // D3D11 backend: pNativeDevice is ID3D11Device*, pNativeContext is ID3D11DeviceContext*
    ID3D11Device* d3d11Device = static_cast<ID3D11Device*>(pNativeDevice);
    ID3D11DeviceContext* d3d11Context = static_cast<ID3D11DeviceContext*>(pNativeContext);

    if (!d3d11Device || !d3d11Context)
        return false;

    // AddRef since we're taking ownership
    d3d11Device->AddRef();
    d3d11Context->AddRef();

    g_deviceHandle.pNativeDevice = d3d11Device;
    g_deviceHandle.pD3D11On12Device = nullptr;
    g_deviceHandle.pD3D11On12Context = nullptr;
    g_contextHandle.pNativeContext = d3d11Context;
#endif

    return true;
}

void ReleaseBackendDevice()
{
    std::lock_guard<std::mutex> lock(g_backendMutex);

#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
    if (g_d3d11On12Device)
    {
        g_d3d11On12Device.Reset();
    }
    if (g_d3d11On12Context)
    {
        g_d3d11On12Context.Reset();
    }
    g_d3d12Device.Reset();
    g_d3d12CommandQueue.Reset();
#else
    if (g_deviceHandle.pNativeDevice)
    {
        static_cast<ID3D11Device*>(g_deviceHandle.pNativeDevice)->Release();
        g_deviceHandle.pNativeDevice = nullptr;
    }
    if (g_contextHandle.pNativeContext)
    {
        static_cast<ID3D11DeviceContext*>(g_contextHandle.pNativeContext)->Release();
        g_contextHandle.pNativeContext = nullptr;
    }
#endif

    g_deviceHandle.pD3D11On12Device = nullptr;
    g_deviceHandle.pD3D11On12Context = nullptr;
}

DeviceContextPair GetDeviceContextPair()
{
    std::lock_guard<std::mutex> lock(g_backendMutex);
    DeviceContextPair pair;
    pair.device = g_deviceHandle;
    pair.context = g_contextHandle;
    return pair;
}

bool IsBackendConfigured()
{
    std::lock_guard<std::mutex> lock(g_backendMutex);
    return g_deviceHandle.IsValid() && g_contextHandle.IsValid();
}

const char* GetBackendName()
{
#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
    return "D3D12 (D3D11On12)";
#else
    return "D3D11";
#endif
}

ID3D11Buffer* CreateConstantBuffer(ID3D11Device* device, const void* desc)
{
    if (!device)
        return nullptr;

    ID3D11Buffer* buffer = nullptr;
    HRESULT hr = device->CreateBuffer(static_cast<const D3D11_BUFFER_DESC*>(desc), nullptr, &buffer);
    return SUCCEEDED(hr) ? buffer : nullptr;
}

void ReleaseBuffer(ID3D11Buffer* buffer)
{
    if (buffer)
        buffer->Release();
}

void BindConstantBuffer(ID3D11DeviceContext* context, ID3D11Buffer* buffer, UINT slot)
{
    if (context && buffer)
        context->PSSetConstantBuffers(slot, 1, &buffer);
}

void BindShaderResource(ID3D11DeviceContext* context, ID3D11ShaderResourceView* srv, UINT slot)
{
    if (context && srv)
        context->PSSetShaderResources(slot, 1, &srv);
}

void MapBuffer(ID3D11DeviceContext* context, ID3D11Buffer* buffer, void** ppData)
{
    if (!context || !buffer || !ppData)
        return;

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        *ppData = mapped.pData;
    }
    else
    {
        *ppData = nullptr;
    }
}

void UnmapBuffer(ID3D11DeviceContext* context, ID3D11Buffer* buffer)
{
    if (context && buffer)
        context->Unmap(buffer, 0);
}

} // namespace NS::Graphics
