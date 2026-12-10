#pragma once
#include <cstdint>

// Graphics backend abstraction for Northstar material system.
// Supports D3D11 (native) and D3D12 (via D3D11On12).
//
// The backend is selected at compile time via NORTHSTAR_GRAPHICS_BACKEND macro:
//   NORTHSTAR_GRAPHICS_BACKEND_D3D11 = 0 (default, native D3D11)
//   NORTHSTAR_GRAPHICS_BACKEND_D3D12 = 1 (D3D12 via D3D11On12)

// Forward declarations for D3D11 interfaces (used by both backends)
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Buffer;
struct ID3D11ShaderResourceView;

namespace NS::Graphics
{
    enum class BackendType
    {
        D3D11 = 0,
        D3D12 = 1
    };

    // Compile-time backend selection
#if defined(NORTHSTAR_GRAPHICS_BACKEND_D3D12)
    constexpr BackendType kActiveBackend = BackendType::D3D12;
#else
    constexpr BackendType kActiveBackend = BackendType::D3D11;
#endif

    // Backend-agnostic device handle
    // For D3D11: wraps ID3D11Device*
    // For D3D12: wraps ID3D12Device* (with D3D11On12 device created on demand)
    struct DeviceHandle
    {
        void* pNativeDevice = nullptr;  // ID3D11Device* or ID3D12Device*
        void* pD3D11On12Device = nullptr; // Only for D3D12 backend: ID3D11Device* from D3D11On12
        void* pD3D11On12Context = nullptr; // Only for D3D12 backend: ID3D11DeviceContext* from D3D11On12

        // Returns the D3D11 device pointer for API calls
        ID3D11Device* GetD3D11Device() const
        {
            if (kActiveBackend == BackendType::D3D12)
                return static_cast<ID3D11Device*>(pD3D11On12Device);
            return static_cast<ID3D11Device*>(pNativeDevice);
        }

        // Returns the D3D11 device context pointer for API calls
        ID3D11DeviceContext* GetD3D11DeviceContext() const
        {
            if (kActiveBackend == BackendType::D3D12)
                return static_cast<ID3D11DeviceContext*>(pD3D11On12Context);
            return nullptr; // Context handled separately in D3D11 backend
        }

        bool IsValid() const
        {
            if (kActiveBackend == BackendType::D3D12)
                return pD3D11On12Device != nullptr && pD3D11On12Context != nullptr;
            return pNativeDevice != nullptr;
        }
    };

    // Backend-agnostic context handle
    struct ContextHandle
    {
        void* pNativeContext = nullptr; // ID3D11DeviceContext* (D3D11) or unused (D3D12)

        ID3D11DeviceContext* GetD3D11DeviceContext() const
        {
            return static_cast<ID3D11DeviceContext*>(pNativeContext);
        }

        bool IsValid() const
        {
            return pNativeContext != nullptr;
        }
    };

    // Coherent pair of device and context
    struct DeviceContextPair
    {
        DeviceHandle device;
        ContextHandle context;

        bool IsValid() const
        {
            if (kActiveBackend == BackendType::D3D12)
                return device.IsValid() && context.IsValid();
            return device.IsValid() && context.IsValid();
        }

        ID3D11Device* GetD3D11Device() const { return device.GetD3D11Device(); }
        ID3D11DeviceContext* GetD3D11DeviceContext() const
        {
            if (kActiveBackend == BackendType::D3D12)
                return device.GetD3D11DeviceContext();
            return context.GetD3D11DeviceContext();
        }
    };

    // Backend initialization/shutdown
    bool InitializeBackend();
    void ShutdownBackend();

    // Backend-specific device creation (called by platform/host code)
    // Desktop D3D11: hooks D3D11CreateDevice, returns ID3D11Device*
    // Desktop D3D12: hooks D3D12CreateDevice, creates D3D11On12 device
    // UWP D3D11: host provides ID3D11Device*
    // UWP D3D12: host provides ID3D12Device*, we create D3D11On12
    bool CreateBackendDevice(void* pNativeDevice, void* pNativeContext = nullptr);
    void ReleaseBackendDevice();

    // Get current device/context pair
    DeviceContextPair GetDeviceContextPair();

    // Check if backend is configured
    bool IsBackendConfigured();

    // Backend type query
    constexpr BackendType GetActiveBackendType() { return kActiveBackend; }
    const char* GetBackendName();

    // Buffer creation (backend-agnostic)
    // Returns ID3D11Buffer* for both backends (D3D11On12 buffers work with D3D11 API)
    ID3D11Buffer* CreateConstantBuffer(ID3D11Device* device, const void* desc);
    void ReleaseBuffer(ID3D11Buffer* buffer);

    // Resource binding helpers (backend-agnostic, use D3D11 API)
    void BindConstantBuffer(ID3D11DeviceContext* context, ID3D11Buffer* buffer, uint32_t slot);
    void BindShaderResource(ID3D11DeviceContext* context, ID3D11ShaderResourceView* srv, uint32_t slot);
    void MapBuffer(ID3D11DeviceContext* context, ID3D11Buffer* buffer, void** ppData);
    void UnmapBuffer(ID3D11DeviceContext* context, ID3D11Buffer* buffer);

} // namespace NS::Graphics
