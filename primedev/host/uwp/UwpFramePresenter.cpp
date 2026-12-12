#include "UwpFramePresenter.h"
#include "UwpStartupTrace.h"

#include <d3dcompiler.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Graphics.Display.Core.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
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

		struct Glyph
		{
			char character;
			uint8_t rows[7];
		};

		// Compact 5x7 uppercase font. Text is batched into the same vertex buffer
		// as panels and controls, so no texture framework or per-glyph draw is needed.
		constexpr Glyph kGlyphs[] = {
			{'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},	{'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
			{'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},	{'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
			{'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},	{'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
			{'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},	{'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
			{'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},	{'J', {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}},
			{'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},	{'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
			{'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},	{'N', {0x11, 0x19, 0x19, 0x15, 0x13, 0x13, 0x11}},
			{'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},	{'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
			{'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},	{'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
			{'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},	{'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
			{'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},	{'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
			{'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}},	{'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
			{'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},	{'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
			{'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},	{'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
			{'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},	{'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
			{'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},	{'5', {0x1F, 0x10, 0x10, 0x1E, 0x01, 0x01, 0x1E}},
			{'6', {0x0E, 0x10, 0x10, 0x1E, 0x11, 0x11, 0x0E}},	{'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
			{'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},	{'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E}},
			{':', {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}},	{'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}},
			{',', {0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x08}},	{'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
			{'_', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}},	{'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
			{'\\', {0x10, 0x08, 0x08, 0x04, 0x02, 0x02, 0x01}}, {'+', {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}},
			{'[', {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E}},	{']', {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E}},
			{'(', {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}},	{')', {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}},
			{'<', {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02}},	{'>', {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08}},
			{'=', {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}},	{'!', {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}},
			{'?', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04}},
		};
		constexpr uint8_t kUnknownGlyph[7] = {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04};

		const uint8_t* GlyphRows(char character)
		{
			for (const auto& glyph : kGlyphs)
			{
				if (glyph.character == character)
					return glyph.rows;
			}
			return kUnknownGlyph;
		}

		constexpr float kWhite[] = {0.92f, 0.96f, 1.0f, 1.0f};
		constexpr float kMuted[] = {0.48f, 0.60f, 0.72f, 1.0f};
		constexpr float kAccent[] = {0.20f, 0.88f, 0.62f, 1.0f};
		constexpr float kBlue[] = {0.20f, 0.55f, 0.95f, 1.0f};
		constexpr float kPanel[] = {0.045f, 0.085f, 0.14f, 1.0f};
		constexpr float kPanelBorder[] = {0.10f, 0.19f, 0.29f, 1.0f};
		constexpr float kButton[] = {0.075f, 0.14f, 0.22f, 1.0f};
		constexpr float kDark[] = {0.01f, 0.02f, 0.035f, 1.0f};
	} // namespace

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

		DXGI_SWAP_CHAIN_DESC1 description {};
		description.Width = static_cast<UINT>(window.Bounds().Width);
		description.Height = static_cast<UINT>(window.Bounds().Height);
		try
		{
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
			const double scale = winrt::Windows::Graphics::Display::DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel();
			description.Width = static_cast<UINT>(std::lround(window.Bounds().Width * scale));
			description.Height = static_cast<UINT>(std::lround(window.Bounds().Height * scale));
		}
		if (description.Width == 0)
			description.Width = 1920;
		if (description.Height == 0)
			description.Height = 1080;
		WriteStartupTrace("Graphics: swapchain resolution " + std::to_string(description.Width) + "x" + std::to_string(description.Height));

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

		D3D11_TEXTURE2D_DESC backBufferDescription {};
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
			"NorthstarLauncherUI",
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
			"NorthstarLauncherUI",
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

		m_vertexCapacity = 32768;
		m_vertices.reserve(m_vertexCapacity);
		D3D11_BUFFER_DESC bufferDescription {};
		bufferDescription.ByteWidth = sizeof(ColorVertex) * m_vertexCapacity;
		bufferDescription.Usage = D3D11_USAGE_DYNAMIC;
		bufferDescription.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		bufferDescription.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		return m_device->CreateBuffer(&bufferDescription, nullptr, m_vertexBuffer.GetAddressOf());
	}

	void FramePresenter::DrawQuad(LauncherRegion const& region, const float color[4])
	{
		const float left = region.left * 2.0f - 1.0f;
		const float right = region.right * 2.0f - 1.0f;
		const float top = 1.0f - region.top * 2.0f;
		const float bottom = 1.0f - region.bottom * 2.0f;
		m_vertices.insert(
			m_vertices.end(),
			{
				{left, top, color[0], color[1], color[2], color[3]},
				{right, top, color[0], color[1], color[2], color[3]},
				{left, bottom, color[0], color[1], color[2], color[3]},
				{left, bottom, color[0], color[1], color[2], color[3]},
				{right, top, color[0], color[1], color[2], color[3]},
				{right, bottom, color[0], color[1], color[2], color[3]},
			});
	}

	float FramePresenter::TextWidth(std::string_view text, float height) const
	{
		if (text.empty() || m_viewport.Width <= 0.0f || m_viewport.Height <= 0.0f)
			return 0.0f;
		const float pixelWidth = (height / 7.0f) * (m_viewport.Height / m_viewport.Width);
		return (text.size() * 6 - 1) * pixelWidth;
	}

	void FramePresenter::DrawText(std::string_view text, float x, float y, float height, const float color[4])
	{
		if (m_viewport.Width <= 0.0f || m_viewport.Height <= 0.0f)
			return;
		const float pixelHeight = height / 7.0f;
		const float pixelWidth = pixelHeight * (m_viewport.Height / m_viewport.Width);
		for (const char rawCharacter : text)
		{
			const char character = rawCharacter >= 'a' && rawCharacter <= 'z' ? rawCharacter - 'a' + 'A' : rawCharacter;
			if (character != ' ')
			{
				const uint8_t* rows = GlyphRows(character);
				for (uint32_t row = 0; row < 7; ++row)
				{
					for (uint32_t column = 0; column < 5; ++column)
					{
						if ((rows[row] & (0x10U >> column)) == 0)
							continue;
						DrawQuad(
							{x + column * pixelWidth, y + row * pixelHeight, x + (column + 1) * pixelWidth, y + (row + 1) * pixelHeight},
							color);
					}
				}
			}
			x += pixelWidth * 6.0f;
		}
	}

	void FramePresenter::DrawTextCentered(std::string_view text, float centerX, float y, float height, const float color[4])
	{
		DrawText(text, centerX - TextWidth(text, height) * 0.5f, y, height, color);
	}

	HRESULT FramePresenter::FlushVertices()
	{
		if (m_vertices.empty())
			return S_OK;
		if (m_vertices.size() > m_vertexCapacity)
		{
			m_vertexCapacity = static_cast<UINT>((m_vertices.size() + 32767) / 32768 * 32768);
			D3D11_BUFFER_DESC description {};
			description.ByteWidth = sizeof(ColorVertex) * m_vertexCapacity;
			description.Usage = D3D11_USAGE_DYNAMIC;
			description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			Microsoft::WRL::ComPtr<ID3D11Buffer> expandedBuffer;
			const HRESULT createResult = m_device->CreateBuffer(&description, nullptr, expandedBuffer.GetAddressOf());
			if (FAILED(createResult))
				return createResult;
			m_vertexBuffer = expandedBuffer;
		}

		D3D11_MAPPED_SUBRESOURCE mapped {};
		const HRESULT hr = m_context->Map(m_vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr))
			return hr;
		memcpy(mapped.pData, m_vertices.data(), m_vertices.size() * sizeof(ColorVertex));
		m_context->Unmap(m_vertexBuffer.Get(), 0);
		const UINT stride = sizeof(ColorVertex);
		const UINT offset = 0;
		m_context->IASetVertexBuffers(0, 1, m_vertexBuffer.GetAddressOf(), &stride, &offset);
		m_context->Draw(static_cast<UINT>(m_vertices.size()), 0);
		return S_OK;
	}

	HRESULT FramePresenter::Present(LauncherUiState const& state)
	{
		m_input = state;
		if (!m_context || !m_swapChain || !m_renderTarget || !m_vertexBuffer)
			return E_FAIL;
		m_vertices.clear();

		float clearColor[] = {0.018f, 0.035f, 0.065f, 1.0f};
		m_context->OMSetRenderTargets(1, m_renderTarget.GetAddressOf(), nullptr);
		m_context->ClearRenderTargetView(m_renderTarget.Get(), clearColor);
		m_context->RSSetViewports(1, &m_viewport);
		m_context->IASetInputLayout(m_inputLayout.Get());
		m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		m_context->VSSetShader(m_vertexShader.Get(), nullptr, 0);
		m_context->PSSetShader(m_pixelShader.Get(), nullptr, 0);

		auto clipped = [](std::string value, std::size_t limit)
		{
			if (value.size() > limit)
				value = value.substr(0, limit - 3) + "...";
			return value;
		};
		auto button = [this, &clipped](uint32_t index, std::string const& label, std::string const& hint, bool available = true)
		{
			const auto region = LauncherControlRegion(m_input, index);
			if (region.bottom < kLauncherBodyTop || region.top > kLauncherBodyBottom)
				return;
			const bool focused = m_input.focusedControl == static_cast<int>(index);
			const bool hovered = m_input.hoverControl == static_cast<int>(index);
			const bool pressed = m_input.pressedControl == static_cast<int>(index);
			DrawQuad(
				{region.left - 0.002f, region.top - 0.003f, region.right + 0.002f, region.bottom + 0.003f},
				focused ? kAccent : (hovered ? kBlue : kPanelBorder));
			DrawQuad(region, pressed ? kPanelBorder : kButton);
			DrawText(clipped(label, 68), region.left + 0.018f, region.top + 0.015f, 0.020f, available ? kWhite : kMuted);
			DrawText(clipped(hint, 94), region.left + 0.018f, region.top + 0.060f, 0.012f, focused ? kAccent : kMuted);
			if (focused)
				DrawText(">", region.right - 0.032f, region.top + 0.022f, 0.023f, kAccent);
		};

		// Persistent top status strip.
		DrawText("NORTHSTAR LAUNCHER", 0.04f, 0.025f, 0.034f, kWhite);
		const std::string breadcrumb = m_input.storageReady ? "STORAGE READY" : "STORAGE SETUP";
		DrawText(
			clipped(
				breadcrumb + "  >  " + (m_input.eaReady && m_input.steamReady ? "AUTH READY" : "AUTH SETUP") + "  >  " +
					(m_input.runtimeReady ? "RUNTIME READY" : "DIAGNOSTIC MODE"),
				104),
			0.04f,
			0.078f,
			0.014f,
			kMuted);
		DrawText(
			m_input.controllerConnected ? "GAMEPAD READY" : "GAMEPAD --",
			0.80f,
			0.035f,
			0.016f,
			m_input.controllerConnected ? kAccent : kMuted);

		const char* tabLabels[] = {"OVERVIEW", "STORAGE + DEPOT", "AUTH + LAN PORTAL"};
		for (uint32_t index = 0; index < kLauncherTabCount; ++index)
		{
			const auto region = LauncherTabRegion(index);
			const bool active = static_cast<uint32_t>(m_input.view) == index;
			const bool hovered = m_input.hoverTab == static_cast<int>(index);
			const bool pressed = m_input.pressedTab == static_cast<int>(index);
			DrawQuad(region, active ? kPanelBorder : (pressed ? kPanel : kButton));
			DrawQuad(
				{region.left, region.bottom - 0.006f, region.right, region.bottom}, active ? kAccent : (hovered ? kBlue : kPanelBorder));
			DrawTextCentered(tabLabels[index], (region.left + region.right) * 0.5f, region.top + 0.018f, 0.016f, active ? kAccent : kWhite);
		}

		// Only the tab body is scissored. The top strip and launch bar never scroll.
		const D3D11_RECT bodyClip = {
			static_cast<LONG>(0.04f * m_viewport.Width),
			static_cast<LONG>(kLauncherBodyTop * m_viewport.Height),
			static_cast<LONG>(0.96f * m_viewport.Width),
			static_cast<LONG>(kLauncherBodyBottom * m_viewport.Height)};
		m_context->RSSetScissorRects(1, &bodyClip);

		if (m_input.view == LauncherView::Overview)
		{
			const std::string auth = m_input.eaReady && m_input.steamReady ? "EA + STEAM READY" : "ACTION REQUIRED";
			const std::string runtime = m_input.runtimeReady && m_input.memoryReady ? "RUNTIME + 5 GB GUARD READY" : "SAFE DIAGNOSTIC MODE";
			const std::string cards[][3] = {
				{"GAME FOLDER", m_input.storageReady ? "READY" : "NOT CONFIGURED", m_input.storagePath + " // OPEN STORAGE + DEPOT"},
				{"AUTH TOKENS", auth, m_input.authDetail + " // OPEN AUTH + LAN"},
				{"DIAGNOSTICS DESTINATION",
				 m_input.diagnosticsFallback ? "LOCALSTATE FALLBACK" : (m_input.diagnosticsExternal ? "EXTERNAL" : "LOCALSTATE"),
				 m_input.diagnosticsDetail + " // " + m_input.diagnosticsPath},
				{"RUNTIME + MEMORY", runtime, m_input.runtimeDetail + " // " + m_input.memoryDetail + " // " + m_input.preflightDetail},
				{"LOCAL LAN TOKEN PORTAL",
				 m_input.portalActive ? "LISTENING :8471" : "STOPPED",
				 m_input.portalActive ? m_input.portalUrl + " // OPEN AUTH + LAN" : "OPEN AUTH + LAN TO START"},
			};
			for (uint32_t index = 0; index < kLauncherControlCount; ++index)
				button(index, cards[index][0] + "  //  " + cards[index][1], cards[index][2], index != 3 || m_input.runtimeReady);
		}
		else if (m_input.view == LauncherView::Storage)
		{
			const std::size_t optionCount = m_input.storageOptions.size();
			for (uint32_t index = 0; index < m_input.BodyControlCount(); ++index)
			{
				std::string label;
				std::string hint;
				if (index < optionCount)
				{
					const auto& option = m_input.storageOptions[index];
					label = "DRIVE  //  " + option.path;
					hint = option.availableBytes > 0 ? std::to_string(option.availableBytes / 1073741824ULL) + " GB FREE"
													 : "ACCESS CHECK REQUIRED";
					if (option.availableBytes > 0 && !option.spaceEnough)
						hint += " // LOW FOR 50 GB DEPOT";
				}
				else
					switch (index - optionCount)
					{
					case 0:
						label = "BROWSE GAME FOLDER";
						hint = "FOLDER PICKER + PERSISTED FUTUREACCESSLIST GRANT";
						break;
					case 1:
						label = "RESCAN DRIVES + DEPOT SPACE";
						hint = "D:\\DEVELOPMENTFILES + USB // CURRENT: " + m_input.depotTarget;
						break;
					case 2:
					{
						const bool active = m_input.depotDownloadActive && !m_input.depotDownloadPaused && !m_input.depotDownloadComplete;
						const bool paused = m_input.depotDownloadPaused && !m_input.depotDownloadComplete;
						const bool complete = m_input.depotDownloadComplete;
						if (active)
							label = "PAUSE TITANFALL 2 DOWNLOAD";
						else if (paused)
							label = "RESUME TITANFALL 2 DOWNLOAD";
						else
							label = "DOWNLOAD / UPDATE TITANFALL 2";
						std::string progress;
						if (m_input.totalBytes > 0)
							progress = std::to_string(m_input.bytesDownloaded / 1073741824ULL) + " / " +
									   std::to_string(m_input.totalBytes / 1073741824ULL) + " GB";
						else
							progress = "0 / 0 GB";
						hint = progress + "  //  " + clipped(m_input.depotDownloadActivity, 48) + "  //  " + m_input.depotTarget;
					}
					break;
					case 3:
						label = "DIAGNOSTICS: USE LOCALSTATE";
						hint = "DEFAULT + GUARANTEED APPCONTAINER STORAGE";
						break;
					case 4:
						label = "DIAGNOSTICS: USE D:\\DEVELOPMENTFILES";
						hint = "AUTOMATIC LOCALSTATE FALLBACK IF UNAVAILABLE OR READ-ONLY";
						break;
					default:
						label = "DIAGNOSTICS: CHOOSE ANOTHER FOLDER";
						hint = "PICKER + FUTUREACCESSLIST // ACTIVE: " + m_input.diagnosticsPath;
						break;
					}
				button(index, label, hint);
			}
		}
		else
		{
			button(
				0,
				"EA AUTH  //  " + std::string(m_input.eaReady ? "READY" : "CONFIGURE"),
				"REMID + SID + BEARER // MASKED ENTRY; NEVER LOGGED",
				m_input.eaReady);
			button(
				1,
				"STEAM AUTH  //  " + std::string(m_input.steamReady ? "READY" : "CONFIGURE"),
				"AUTH TICKET + OPTIONAL DEPOT KEY // MASKED ENTRY",
				m_input.steamReady);
			const auto portal = LauncherControlRegion(m_input, 2);
			const bool focused = m_input.focusedControl == 2;
			DrawQuad(
				{portal.left - 0.002f, portal.top - 0.003f, portal.right + 0.002f, portal.bottom + 0.003f},
				focused ? kAccent : (m_input.hoverControl == 2 ? kBlue : kPanelBorder));
			DrawQuad(portal, m_input.pressedControl == 2 ? kPanelBorder : kButton);
			DrawText(
				"LOCAL LAN TOKEN PORTAL  //  " + m_input.portalStatus,
				portal.left + 0.018f,
				portal.top + 0.014f,
				0.019f,
				m_input.portalActive ? kAccent : kWhite);
			DrawText(
				m_input.portalActive ? "TOGGLE: STOP LISTENER" : "TOGGLE: START LISTENER ON PORT 8471",
				portal.left + 0.018f,
				portal.top + 0.054f,
				0.014f,
				kWhite);
			DrawText(
				clipped(m_input.portalActive ? m_input.portalUrl : "HTTP://<XBOX-LAN-IP>:8471", 84),
				portal.left + 0.018f,
				portal.top + 0.091f,
				0.018f,
				kBlue);
			DrawText(
				m_input.portalActive ? "ONE-TIME PIN: " + m_input.portalPin : "ONE-TIME PIN: ------",
				portal.left + 0.018f,
				portal.top + 0.134f,
				0.025f,
				kAccent);
			DrawText(
				"POST /SUBMIT // PIN REQUIRED // SECRETS SAVED TO LOCALSTATE; NEVER ECHOED",
				portal.left + 0.018f,
				portal.top + 0.185f,
				0.012f,
				kMuted);
			DrawText(
				"LAN HTTP IS UNENCRYPTED; STOP AFTER SAVE OR BEFORE SUSPEND", portal.left + 0.018f, portal.top + 0.220f, 0.012f, kMuted);
		}

		m_context->RSSetScissorRects(0, nullptr);

		// Compact live status above the persistent bottom launch bar.
		DrawText(clipped(m_input.statusMessage, 124), 0.04f, 0.817f, 0.014f, m_input.runtimeReady ? kWhite : kAccent);
		for (uint32_t index = 0; index < kLauncherBottomControlCount; ++index)
		{
			const uint32_t control = m_input.BodyControlCount() + index;
			const auto region = LaunchBarRegion(index);
			const bool focused = m_input.focusedControl == static_cast<int>(control);
			const bool hovered = m_input.hoverControl == static_cast<int>(control);
			const bool launch = index == 0;
			const bool available = !launch || m_input.LaunchAvailable();
			DrawQuad(
				{region.left - 0.002f, region.top - 0.003f, region.right + 0.002f, region.bottom + 0.003f},
				focused ? kAccent : (hovered ? kBlue : kPanelBorder));
			DrawQuad(region, m_input.pressedControl == static_cast<int>(control) ? kPanelBorder : kButton);
			DrawText(
				launch ? "LAUNCH NORTHSTAR" : "RUN DIAGNOSTICS",
				region.left + 0.020f,
				region.top + 0.014f,
				0.021f,
				available ? kWhite : kMuted);
			DrawText(
				launch ? (m_input.LaunchAvailable() ? "ALL PRE-FLIGHT GATES READY" : "LOCKED // READINESS + RUNTIME + MEMORY")
					   : clipped("WRITE BREADCRUMBS // " + m_input.diagnosticsPath, 48),
				region.left + 0.020f,
				region.top + 0.049f,
				0.011f,
				focused ? kAccent : kMuted);
		}
		DrawText(
			"DPAD/ARROWS: FOCUS   LB/RB OR LEFT/RIGHT: TAB   A/ENTER: CONFIRM   WHEEL: SCROLL   B: BACK", 0.04f, 0.956f, 0.012f, kMuted);

		const float halfSize = 0.012f;
		DrawQuad(
			{(std::max)(0.0f, m_input.mouse.pointerX - halfSize),
			 (std::max)(0.0f, m_input.mouse.pointerY - halfSize),
			 (std::min)(1.0f, m_input.mouse.pointerX + halfSize),
			 (std::min)(1.0f, m_input.mouse.pointerY + halfSize)},
			kDark);
		DrawQuad(
			{(std::max)(0.0f, m_input.mouse.pointerX - halfSize * 0.55f),
			 (std::max)(0.0f, m_input.mouse.pointerY - halfSize * 0.55f),
			 (std::min)(1.0f, m_input.mouse.pointerX + halfSize * 0.55f),
			 (std::min)(1.0f, m_input.mouse.pointerY + halfSize * 0.55f)},
			kWhite);

		const HRESULT flushResult = FlushVertices();
		if (FAILED(flushResult))
			return flushResult;
		return m_swapChain->Present(1, 0);
	}

} // namespace northstar::uwp
