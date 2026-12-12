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

		auto panel = [this](LauncherRegion const& region)
		{
			DrawQuad({region.left - 0.002f, region.top - 0.003f, region.right + 0.002f, region.bottom + 0.003f}, kPanelBorder);
			DrawQuad(region, kPanel);
		};
		auto clipped = [](std::string value, std::size_t limit)
		{
			if (value.size() > limit)
				value = value.substr(0, limit - 3) + "...";
			return value;
		};

		if (m_input.view == LauncherView::Storage)
		{
			DrawText("GAME STORAGE", 0.05f, 0.055f, 0.044f, kWhite);
			DrawText("DEV MODE + USB // FILES STAY IN PLACE", 0.052f, 0.125f, 0.018f, kMuted);
			DrawText("SLICE 8", 0.855f, 0.065f, 0.026f, kAccent);
			DrawText("SELECT A SCANNED LOCATION OR USE THE BROKERED FOLDER PICKER.", 0.30f, 0.16f, 0.018f, kMuted);
			const std::size_t optionCount = m_input.storageOptions.size();
			const uint32_t controlCount = m_input.ControlCount();
			for (uint32_t index = 0; index < controlCount; ++index)
			{
				const bool focused = m_input.focusedControl == static_cast<int>(index);
				const bool hovered = m_input.hoverControl == static_cast<int>(index);
				const bool pressed = m_input.pressedControl == static_cast<int>(index);
				const auto region = StorageControlRegion(index);
				DrawQuad(
					{region.left - 0.003f, region.top - 0.003f, region.right + 0.003f, region.bottom + 0.003f},
					focused ? kAccent : (hovered ? kBlue : kPanelBorder));
				DrawQuad(region, pressed ? kPanelBorder : kButton);
				std::string label;
				std::string hint;
				if (index < optionCount)
				{
					const auto& option = m_input.storageOptions[index];
					label = option.path;
					hint = option.availableBytes > 0 ? std::to_string(option.availableBytes / 1073741824ULL) + " GB FREE"
													 : "ACCESS CHECK REQUIRED";
					if (option.availableBytes > 0 && !option.spaceEnough)
						hint += " // LOW FOR 50 GB DEPOT";
				}
				else if (index == optionCount)
				{
					label = "BROWSE WITH FOLDER PICKER";
					hint = "FUTUREACCESSLIST GRANT PERSISTS";
				}
				else if (index == optionCount + 1)
				{
					label = "RESCAN DRIVES";
					hint = "D:\DEVELOPMENTFILES + USB";
				}
				else
				{
					label = "BACK TO LAUNCHER";
					hint = "B / BACK ALSO RETURNS";
				}
				DrawText(clipped(label, 48), region.left + 0.02f, region.top + 0.010f, 0.019f, kWhite);
				DrawText(clipped(hint, 62), region.left + 0.02f, region.top + 0.040f, 0.012f, focused ? kAccent : kMuted);
				if (focused)
					DrawText(">", region.right - 0.035f, region.top + 0.020f, 0.024f, kAccent);
			}
		}
		else
		{
			DrawText("NORTHSTAR LAUNCHER", 0.05f, 0.048f, 0.044f, kWhite);
			DrawText("AUTH + EXTERNAL STORAGE // SLICE 7 + 8", 0.052f, 0.115f, 0.018f, kMuted);
			DrawText(
				m_input.controllerConnected ? "GAMEPAD READY" : "GAMEPAD --",
				0.79f,
				0.075f,
				0.018f,
				m_input.controllerConnected ? kAccent : kMuted);

			panel({0.05f, 0.18f, 0.48f, 0.35f});
			DrawText("GAME STORAGE", 0.075f, 0.205f, 0.022f, kMuted);
			DrawText(m_input.storageReady ? "READY" : "NOT CONFIGURED", 0.075f, 0.25f, 0.028f, m_input.storageReady ? kAccent : kWhite);
			DrawText(clipped(m_input.storagePath, 43), 0.075f, 0.305f, 0.014f, kBlue);

			panel({0.05f, 0.38f, 0.48f, 0.56f});
			DrawText("AUTHENTICATION", 0.075f, 0.405f, 0.022f, kMuted);
			DrawText(m_input.eaReady ? "EA: READY" : "EA: NOT READY", 0.075f, 0.452f, 0.022f, m_input.eaReady ? kAccent : kWhite);
			DrawText(
				m_input.steamReady ? "STEAM: READY" : "STEAM: NOT READY", 0.075f, 0.495f, 0.022f, m_input.steamReady ? kAccent : kWhite);
			DrawText(clipped(m_input.authDetail, 46), 0.075f, 0.532f, 0.012f, m_input.editingSecret ? kAccent : kMuted);

			panel({0.05f, 0.59f, 0.48f, 0.77f});
			DrawText("NORTHSTAR + DEPOT", 0.075f, 0.615f, 0.022f, kMuted);
			DrawText(
				m_input.northstarReady ? "DLL READY" : (m_input.hostOnly ? "HOST ONLY" : "DLL NOT READY"),
				0.075f,
				0.66f,
				0.027f,
				m_input.northstarReady ? kAccent : kWhite);
			DrawText(
				m_input.depotReady ? "DEPOT TARGET READY" : "DEPOT TARGET NOT READY",
				0.075f,
				0.705f,
				0.015f,
				m_input.depotReady ? kAccent : kMuted);
			DrawText(
				m_input.LaunchAvailable() ? "LAUNCH GATE: READY" : "LAUNCH GATE: LOCKED",
				0.075f,
				0.738f,
				0.015f,
				m_input.LaunchAvailable() ? kAccent : kBlue);

			if (m_input.portalActive)
			{
				panel({0.05f, 0.79f, 0.48f, 0.92f});
				DrawText("REMOTE TOKEN PORTAL", 0.075f, 0.805f, 0.018f, kAccent);
				DrawText(clipped(m_input.portalUrl, 44), 0.075f, 0.840f, 0.016f, kWhite);
				DrawText("PIN: " + m_input.portalPin, 0.075f, 0.875f, 0.022f, kAccent);
			}

			DrawText("LAUNCHER CONTROLS", 0.575f, 0.19f, 0.022f, kMuted);
			const char* labels[] = {
				"GAME STORAGE", "CONFIGURE EA AUTH", "CONFIGURE STEAM", "LAUNCH NORTHSTAR", "RUN DIAGNOSTICS", "REMOTE TOKEN PORTAL"};
			const char* hints[] = {
				m_input.storageReady ? "SELECTED" : "PICK / SCAN",
				m_input.eaReady ? "READY" : "REMID + SID + TOKEN",
				m_input.steamReady ? "READY" : "APPID 1237970",
				m_input.LaunchAvailable() ? "READY" : "LOCKED",
				"LOCALSTATE",
				m_input.portalActive ? "LISTENING" : "START LAN SERVER"};
			for (uint32_t index = 0; index < kLauncherControlCount; ++index)
			{
				const bool focused = m_input.focusedControl == static_cast<int>(index);
				const bool hovered = m_input.hoverControl == static_cast<int>(index);
				const bool pressed = m_input.pressedControl == static_cast<int>(index);
				const bool available = (index != 3 || m_input.LaunchAvailable());
				auto region = kLauncherControls[index];
				DrawQuad(
					{region.left - 0.003f, region.top - 0.003f, region.right + 0.003f, region.bottom + 0.003f},
					focused ? kAccent : (hovered ? kBlue : kPanelBorder));
				DrawQuad(region, pressed ? kPanelBorder : kButton);
				DrawText(labels[index], region.left + 0.022f, region.top + 0.012f, 0.021f, available ? kWhite : kMuted);
				DrawText(hints[index], region.left + 0.022f, region.top + 0.048f, 0.012f, focused ? kAccent : kMuted);
				if (focused)
					DrawText(">", region.right - 0.035f, region.top + 0.023f, 0.024f, kAccent);
			}
		}

		panel({0.05f, 0.81f, 0.95f, 0.925f});
		DrawText("STATUS / LOCALSTATE", 0.075f, 0.83f, 0.016f, kMuted);
		DrawText(clipped(m_input.statusMessage, 94), 0.075f, 0.86f, 0.018f, kWhite);
		DrawText(clipped(m_input.depotTarget, 92), 0.075f, 0.895f, 0.013f, kBlue);
		DrawText(
			"D-PAD / STICK / ARROWS: NAVIGATE    A / ENTER: CONFIRM    MOUSE: CLICK    B: BACK / NO SUSPEND",
			0.05f,
			0.955f,
			0.014f,
			kMuted);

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
