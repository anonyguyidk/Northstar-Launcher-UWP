#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl.h>
#include <winrt/Windows.UI.Core.h>

#include <string_view>
#include <vector>

#include "UwpLauncherUI.h"

namespace northstar::uwp
{
	// CoreWindow launcher renderer. The app supplies one immutable UI snapshot;
	// storage, Northstar module internals, and native input devices stay outside.
	class FramePresenter
	{
	public:
		HRESULT Initialise(winrt::Windows::UI::Core::CoreWindow const& window);
		HRESULT Present(LauncherUiState const& state);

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
		void DrawQuad(LauncherRegion const& region, const float color[4]);
		void DrawText(std::string_view text, float x, float y, float height, const float color[4]);
		void DrawTextCentered(std::string_view text, float centerX, float y, float height, const float color[4]);
		float TextWidth(std::string_view text, float height) const;
		HRESULT FlushVertices();

		Microsoft::WRL::ComPtr<ID3D11Device> m_device;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
		Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_renderTarget;
		Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vertexShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_pixelShader;
		Microsoft::WRL::ComPtr<ID3D11InputLayout> m_inputLayout;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_vertexBuffer;
		D3D11_VIEWPORT m_viewport {};
		std::vector<ColorVertex> m_vertices;
		UINT m_vertexCapacity = 0;
		LauncherUiState m_input;
	};
} // namespace northstar::uwp
