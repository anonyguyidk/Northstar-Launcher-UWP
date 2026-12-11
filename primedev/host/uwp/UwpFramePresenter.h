#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl.h>
#include <winrt/Windows.UI.Core.h>

namespace northstar::uwp
{
	struct DiagnosticInputState
	{
		bool northstarReady = false;
		bool controllerConnected = false;
		bool keyboardActive = false;
		uint32_t mouseButtons = 0;
		float pointerX = 0.5f;
		float pointerY = 0.5f;
	};

	// Minimal CoreWindow presenter used to prove that the UWP shell reaches
	// visible frame presentation independently of Northstar/game rendering.
	class FramePresenter
	{
	public:
		HRESULT Initialise(winrt::Windows::UI::Core::CoreWindow const& window);
		HRESULT Present();
		void SetDiagnosticInput(DiagnosticInputState const& state) { m_input = state; }

	private:
		Microsoft::WRL::ComPtr<ID3D11Device> m_device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
		Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_renderTarget;
		DiagnosticInputState m_input{};
	};
} // namespace northstar::uwp
