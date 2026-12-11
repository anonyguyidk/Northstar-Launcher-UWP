#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl.h>
#include <winrt/Windows.UI.Core.h>

namespace northstar::uwp
{
	struct DiagnosticTargetRegion
	{
		float left;
		float top;
		float right;
		float bottom;
	};

	inline constexpr DiagnosticTargetRegion kDiagnosticTargets[] = {
		{0.05f, 0.35f, 0.31f, 0.65f},
		{0.37f, 0.35f, 0.63f, 0.65f},
		{0.69f, 0.35f, 0.95f, 0.65f},
	};

	struct DiagnosticInputState
	{
		bool northstarReady = false;
		bool controllerConnected = false;
		bool keyboardActive = false;
		uint32_t mouseButtons = 0;
		float pointerX = 0.5f;
		float pointerY = 0.5f;
		int hoverTarget = -1;
		int pressedTarget = -1;
		int lastClickedTarget = -1;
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
		struct ColorVertex
		{
			float x;
			float y;
			float r;
			float g;
			float b;
			float a;
		};

		HRESULT InitialisePipeline();
		HRESULT DrawQuad(DiagnosticTargetRegion const& region, const float color[4]);

		Microsoft::WRL::ComPtr<ID3D11Device> m_device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
		Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_renderTarget;
		Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vertexShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_pixelShader;
		Microsoft::WRL::ComPtr<ID3D11InputLayout> m_inputLayout;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_vertexBuffer;
		D3D11_VIEWPORT m_viewport{};
		DiagnosticInputState m_input{};
	};
} // namespace northstar::uwp
