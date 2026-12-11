#include "UwpFramePresenter.h"
#include "UwpStartupTrace.h"

#include <d3dcompiler.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Graphics.Display.Core.h>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace northstar::uwp
{
	namespace
	{
		constexpr char kShaderSource[] = R"(
struct VertexOutput
{
    float4 position : SV_POSITION;
    float4 color : COLOR;
};
VertexOutput VSMain(float2 position : POSITION, float4 color : COLOR)
{
    VertexOutput output;
    output.position = float4(position, 0.0f, 1.0f);
    output.color = color;
    return output;
}
float4 PSMain(VertexOutput input) : SV_TARGET
{
    return input.color;
}
)";
	}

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
		description.Width = static_cast<UINT>(window.Bounds().Width);
		description.Height = static_cast<UINT>(window.Bounds().Height);
		try
		{
			// Xbox CoreWindow uses view pixels, not necessarily the TV's physical
			// output size. Render at the actual HDMI mode to avoid upscale blur.
			auto hdmi = winrt::Windows::Graphics::Display::Core::HdmiDisplayInformation::GetForCurrentView();
			if (hdmi)
			{
				const auto mode = hdmi.GetCurrentDisplayMode();
				if (mode && mode.ResolutionWidthInRawPixels() > 0 && mode.ResolutionHeightInRawPixels() > 0)
				{
					description.Width = mode.ResolutionWidthInRawPixels();
					description.Height = mode.ResolutionHeightInRawPixels();
				}
			}
		}
		catch (...)
		{
			// Non-Xbox fallback uses the CoreWindow's raw-pixel scale.
			const double scale = winrt::Windows::Graphics::Display::DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel();
			description.Width = static_cast<UINT>(std::lround(window.Bounds().Width * scale));
			description.Height = static_cast<UINT>(std::lround(window.Bounds().Height * scale));
		}
		if (description.Width == 0)
			description.Width = 1920;
		if (description.Height == 0)
			description.Height = 1080;
		WriteStartupTrace(
			"Graphics: swapchain resolution " + std::to_string(description.Width) + "x" + std::to_string(description.Height));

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
		hr = m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, m_renderTarget.GetAddressOf());
		if (FAILED(hr))
			return hr;

		D3D11_TEXTURE2D_DESC backBufferDescription{};
		backBuffer->GetDesc(&backBufferDescription);
		m_viewport.TopLeftX = 0.0f;
		m_viewport.TopLeftY = 0.0f;
		m_viewport.Width = static_cast<float>(backBufferDescription.Width);
		m_viewport.Height = static_cast<float>(backBufferDescription.Height);
		m_viewport.MinDepth = 0.0f;
		m_viewport.MaxDepth = 1.0f;
		return InitialisePipeline();
	}

	HRESULT FramePresenter::InitialisePipeline()
	{
		Microsoft::WRL::ComPtr<ID3DBlob> vertexBytecode;
		Microsoft::WRL::ComPtr<ID3DBlob> errors;
		HRESULT hr = D3DCompile(
			kShaderSource,
			sizeof(kShaderSource),
			"NorthstarDiagnosticUI",
			nullptr,
			nullptr,
			"VSMain",
			"vs_4_0",
			0,
			0,
			vertexBytecode.GetAddressOf(),
			errors.GetAddressOf());
		if (FAILED(hr))
			return hr;
		hr = m_device->CreateVertexShader(
			vertexBytecode->GetBufferPointer(), vertexBytecode->GetBufferSize(), nullptr, m_vertexShader.GetAddressOf());
		if (FAILED(hr))
			return hr;

		const D3D11_INPUT_ELEMENT_DESC elements[] = {
			{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
			{"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
		};
		hr = m_device->CreateInputLayout(
			elements,
			static_cast<UINT>(std::size(elements)),
			vertexBytecode->GetBufferPointer(),
			vertexBytecode->GetBufferSize(),
			m_inputLayout.GetAddressOf());
		if (FAILED(hr))
			return hr;

		Microsoft::WRL::ComPtr<ID3DBlob> pixelBytecode;
		hr = D3DCompile(
			kShaderSource,
			sizeof(kShaderSource),
			"NorthstarDiagnosticUI",
			nullptr,
			nullptr,
			"PSMain",
			"ps_4_0",
			0,
			0,
			pixelBytecode.GetAddressOf(),
			errors.GetAddressOf());
		if (FAILED(hr))
			return hr;
		hr = m_device->CreatePixelShader(
			pixelBytecode->GetBufferPointer(), pixelBytecode->GetBufferSize(), nullptr, m_pixelShader.GetAddressOf());
		if (FAILED(hr))
			return hr;

		D3D11_BUFFER_DESC bufferDescription{};
		bufferDescription.ByteWidth = sizeof(ColorVertex) * 6;
		bufferDescription.Usage = D3D11_USAGE_DYNAMIC;
		bufferDescription.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		bufferDescription.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		return m_device->CreateBuffer(&bufferDescription, nullptr, m_vertexBuffer.GetAddressOf());
	}

	HRESULT FramePresenter::DrawQuad(DiagnosticTargetRegion const& region, const float color[4])
	{
		const float left = region.left * 2.0f - 1.0f;
		const float right = region.right * 2.0f - 1.0f;
		const float top = 1.0f - region.top * 2.0f;
		const float bottom = 1.0f - region.bottom * 2.0f;
		const ColorVertex vertices[] = {
			{left, top, color[0], color[1], color[2], color[3]},
			{right, top, color[0], color[1], color[2], color[3]},
			{left, bottom, color[0], color[1], color[2], color[3]},
			{left, bottom, color[0], color[1], color[2], color[3]},
			{right, top, color[0], color[1], color[2], color[3]},
			{right, bottom, color[0], color[1], color[2], color[3]},
		};

		D3D11_MAPPED_SUBRESOURCE mapped{};
		const HRESULT hr = m_context->Map(m_vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr))
			return hr;
		memcpy(mapped.pData, vertices, sizeof(vertices));
		m_context->Unmap(m_vertexBuffer.Get(), 0);
		m_context->Draw(6, 0);
		return S_OK;
	}

	HRESULT FramePresenter::Present(DiagnosticInputState const& state)
	{
		// Take one immutable input snapshot for the complete draw/present cycle.
		// Cursor rendering and target hover/press/click visuals therefore cannot
		// observe different native pointer samples within the same frame.
		m_input = state;
		if (!m_context || !m_swapChain || !m_renderTarget || !m_vertexBuffer)
			return E_FAIL;

		float clearColor[] = {0.025f, 0.075f, 0.16f, 1.0f};
		if (m_input.northstarReady)
			clearColor[1] += 0.025f;
		if (m_input.controllerConnected)
			clearColor[1] += 0.04f;
		if (m_input.keyboardActive)
		{
			clearColor[0] = 0.12f;
			clearColor[1] = 0.11f;
			clearColor[2] = 0.025f;
		}

		m_context->OMSetRenderTargets(1, m_renderTarget.GetAddressOf(), nullptr);
		m_context->ClearRenderTargetView(m_renderTarget.Get(), clearColor);
		m_context->RSSetViewports(1, &m_viewport);
		m_context->IASetInputLayout(m_inputLayout.Get());
		m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		m_context->VSSetShader(m_vertexShader.Get(), nullptr, 0);
		m_context->PSSetShader(m_pixelShader.Get(), nullptr, 0);
		const UINT stride = sizeof(ColorVertex);
		const UINT offset = 0;
		m_context->IASetVertexBuffers(0, 1, m_vertexBuffer.GetAddressOf(), &stride, &offset);

		const float targetColors[3][4] = {
			{0.08f, 0.48f, 0.18f, 1.0f},
			{0.08f, 0.24f, 0.62f, 1.0f},
			{0.72f, 0.32f, 0.06f, 1.0f},
		};
		for (int index = 0; index < 3; ++index)
		{
			const bool hovered = m_input.hoverTarget == index;
			const bool pressed = m_input.pressedTarget == index;
			const bool clicked = m_input.lastClickedTarget == index;
			const float borderColor[] = {
				clicked ? 1.0f : hovered ? 0.85f : 0.16f,
				clicked ? 0.85f : hovered ? 0.85f : 0.16f,
				clicked ? 0.05f : hovered ? 0.85f : 0.16f,
				1.0f};
			const auto region = kDiagnosticTargets[index];
			const float expansion = pressed ? 0.012f : 0.006f;
			const DiagnosticTargetRegion border{
				(std::max)(0.0f, region.left - expansion),
				(std::max)(0.0f, region.top - expansion),
				(std::min)(1.0f, region.right + expansion),
				(std::min)(1.0f, region.bottom + expansion)};
			HRESULT hr = DrawQuad(border, borderColor);
			if (FAILED(hr))
				return hr;

			float fill[4] = {
				targetColors[index][0],
				targetColors[index][1],
				targetColors[index][2],
				1.0f};
			if (pressed || hovered)
			{
				fill[0] = (std::min)(1.0f, fill[0] * 1.35f);
				fill[1] = (std::min)(1.0f, fill[1] * 1.35f);
				fill[2] = (std::min)(1.0f, fill[2] * 1.35f);
			}
			hr = DrawQuad(region, fill);
			if (FAILED(hr))
				return hr;
		}

		// Cursor marker: outer dark edge plus a bright center. Its center color
		// mirrors the last successfully clicked target for a simple visual readout.
		const float halfSize = 0.020f;
		const DiagnosticTargetRegion cursorOuter{
			(std::max)(0.0f, m_input.pointerX - halfSize),
			(std::max)(0.0f, m_input.pointerY - halfSize),
			(std::min)(1.0f, m_input.pointerX + halfSize),
			(std::min)(1.0f, m_input.pointerY + halfSize)};
		const float dark[] = {0.0f, 0.0f, 0.0f, 1.0f};
		HRESULT hr = DrawQuad(cursorOuter, dark);
		if (FAILED(hr))
			return hr;
		const float innerSize = halfSize * 0.65f;
		const DiagnosticTargetRegion cursorInner{
			(std::max)(0.0f, m_input.pointerX - innerSize),
			(std::max)(0.0f, m_input.pointerY - innerSize),
			(std::min)(1.0f, m_input.pointerX + innerSize),
			(std::min)(1.0f, m_input.pointerY + innerSize)};
		const float defaultCursor[] = {1.0f, 1.0f, 1.0f, 1.0f};
		const float* cursorColor = m_input.lastClickedTarget >= 0 ? targetColors[m_input.lastClickedTarget] : defaultCursor;
		hr = DrawQuad(cursorInner, cursorColor);
		if (FAILED(hr))
			return hr;
		return m_swapChain->Present(1, 0);
	}
} // namespace northstar::uwp
