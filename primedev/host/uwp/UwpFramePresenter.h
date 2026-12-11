#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl.h>
#include <winrt/Windows.UI.Core.h>

namespace northstar::uwp
{
	// Minimal CoreWindow presenter used to prove that the UWP shell reaches
	// visible frame presentation independently of Northstar/game rendering.
	class FramePresenter
	{
	public:
		HRESULT Initialise(winrt::Windows::UI::Core::CoreWindow const& window);
		HRESULT Present();

	private:
		Microsoft::WRL::ComPtr<ID3D11Device> m_device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
		Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_renderTarget;
	};
} // namespace northstar::uwp
