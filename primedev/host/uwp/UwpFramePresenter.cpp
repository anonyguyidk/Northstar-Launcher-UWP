#include "UwpFramePresenter.h"

#include <iterator>

namespace northstar::uwp
{
	HRESULT FramePresenter::Initialise(winrt::Windows::UI::Core::CoreWindow const& window)
	{
		D3D_FEATURE_LEVEL featureLevels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
		HRESULT hr = D3D11CreateDevice(
			nullptr,
			D3D_DRIVER_TYPE_HARDWARE,
			nullptr,
			D3D11_CREATE_DEVICE_BGRA_SUPPORT,
			featureLevels,
			static_cast<UINT>(std::size(featureLevels)),
			D3D11_SDK_VERSION,
			m_device.GetAddressOf(),
			nullptr,
			m_context.GetAddressOf());
		if (FAILED(hr))
			return hr;

		Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
		hr = m_device.As(&dxgiDevice);
		if (FAILED(hr))
			return hr;

		Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
		hr = dxgiDevice->GetAdapter(adapter.GetAddressOf());
		if (FAILED(hr))
			return hr;

		Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
		hr = adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf()));
		if (FAILED(hr))
			return hr;

		DXGI_SWAP_CHAIN_DESC1 description{};
		description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		description.SampleDesc.Count = 1;
		description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		description.BufferCount = 2;
		description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
		hr = factory->CreateSwapChainForCoreWindow(
			m_device.Get(), winrt::get_unknown(window), &description, nullptr, m_swapChain.GetAddressOf());
		if (FAILED(hr))
			return hr;

		Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
		hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()));
		if (FAILED(hr))
			return hr;
		return m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, m_renderTarget.GetAddressOf());
	}

	HRESULT FramePresenter::Present()
	{
		if (!m_context || !m_swapChain || !m_renderTarget)
			return E_FAIL;

		float clearColor[] = {0.025f, 0.075f, 0.16f, 1.0f};
		if (m_input.northstarReady)
			clearColor[1] += 0.025f;
		if (m_input.controllerConnected)
			clearColor[1] += 0.04f;

		// Native console pointer position contributes a subtle gradient. Button/key
		// states take precedence so each remains obvious during Phase-1 testing.
		clearColor[0] += m_input.pointerX * 0.08f;
		clearColor[2] += m_input.pointerY * 0.08f;
		if (m_input.keyboardActive)
		{
			clearColor[0] = 0.20f;
			clearColor[1] = 0.18f;
			clearColor[2] = 0.025f;
		}
		if (m_input.mouseButtons & 0x01)
		{
			clearColor[0] = 0.30f;
			clearColor[1] = 0.025f;
			clearColor[2] = 0.025f;
		}
		else if (m_input.mouseButtons & 0x02)
		{
			clearColor[0] = 0.025f;
			clearColor[1] = 0.24f;
			clearColor[2] = 0.06f;
		}
		else if (m_input.mouseButtons & 0x04)
		{
			clearColor[0] = 0.03f;
			clearColor[1] = 0.08f;
			clearColor[2] = 0.32f;
		}

		m_context->OMSetRenderTargets(1, m_renderTarget.GetAddressOf(), nullptr);
		m_context->ClearRenderTargetView(m_renderTarget.Get(), clearColor);
		return m_swapChain->Present(1, 0);
	}
} // namespace northstar::uwp
