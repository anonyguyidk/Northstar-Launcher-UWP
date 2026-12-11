// Northstar UWP Host Application
//
// Minimal UWP app that hosts the Northstar module in-process.
// This is the EntryPoint declared in AppxManifest.xml.

#include <windows.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Input.h>
#include <winrt/Windows.Devices.Input.h>

#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

#include "UwpStartupTrace.h"
#include "UwpFramePresenter.h"

#include <Xinput.h>

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>

using winrt::hstring;
using winrt::Windows::ApplicationModel::Core::CoreApplication;
using winrt::Windows::ApplicationModel::Core::CoreApplicationView;
using winrt::Windows::ApplicationModel::Core::IFrameworkView;
using winrt::Windows::ApplicationModel::Core::IFrameworkViewSource;
using winrt::Windows::UI::Core::CoreDispatcher;
using winrt::Windows::UI::Core::CoreProcessEventsOption;
using winrt::Windows::UI::Core::CoreWindow;
using winrt::Windows::UI::Core::CoreWindowEventArgs;
using winrt::Windows::UI::Core::KeyEventArgs;
using winrt::Windows::UI::Core::CharacterReceivedEventArgs;
using winrt::Windows::UI::Core::PointerEventArgs;
using winrt::Windows::UI::Core::VisibilityChangedEventArgs;
using winrt::Windows::UI::Core::WindowActivatedEventArgs;
using winrt::Windows::UI::Core::CorePhysicalKeyStatus;
using winrt::Windows::UI::Core::CoreWindowActivationState;
using winrt::Windows::UI::Input::PointerPointProperties;
using winrt::Windows::UI::Input::PointerUpdateKind;
using winrt::Windows::Devices::Input::MouseDevice;
using winrt::Windows::Devices::Input::MouseEventArgs;
using winrt::Windows::Graphics::Display::DisplayInformation;
using winrt::Windows::System::VirtualKey;

namespace
{
    using InitialiseFn = bool (*)();
    using ClearDeviceFn = void (*)();

    HMODULE s_northstarModule = nullptr;
    InitialiseFn s_initialise = nullptr;
    ClearDeviceFn s_clearDevice = nullptr;
    ClearDeviceFn s_clearContext = nullptr;

    std::string HResultText(HRESULT value)
    {
        char text[16]{};
        std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(value));
        return text;
    }

    HMODULE LoadNorthstarModule()
    {
        __try
        {
            return LoadPackagedLibrary(L"NorthstarDLL.dll", 0);
        }
        __except (northstar::uwp::WriteExceptionTrace("LoadPackagedLibrary/DllMain", GetExceptionInformation()))
        {
            return nullptr;
        }
    }

    bool InitialiseNorthstarModule()
    {
        __try
        {
            return s_initialise();
        }
        __except (northstar::uwp::WriteExceptionTrace("NorthstarUwpHostInitialise", GetExceptionInformation()))
        {
            return false;
        }
    }

    bool LoadNorthstar()
    {
        northstar::uwp::WriteStartupTrace("DLL: before LoadPackagedLibrary(NorthstarDLL.dll)");
        s_northstarModule = LoadNorthstarModule();
        if (!s_northstarModule)
        {
            northstar::uwp::WriteStartupTrace(
                "DLL: LoadPackagedLibrary(NorthstarDLL.dll) returned null, error=" + std::to_string(GetLastError()));
            return false;
        }
        northstar::uwp::WriteStartupTrace("DLL: LoadPackagedLibrary(NorthstarDLL.dll) returned successfully");

        s_initialise = reinterpret_cast<InitialiseFn>(GetProcAddress(s_northstarModule, "NorthstarUwpHostInitialise"));
        s_clearDevice =
            reinterpret_cast<ClearDeviceFn>(GetProcAddress(s_northstarModule, "NorthstarUwpHostClearD3D11Device"));
        s_clearContext = reinterpret_cast<ClearDeviceFn>(
            GetProcAddress(s_northstarModule, "NorthstarUwpHostClearD3D11DeviceContext"));
        if (!s_initialise || !s_clearDevice || !s_clearContext)
        {
            northstar::uwp::WriteStartupTrace(
                "DLL: required Northstar host export missing, error=" + std::to_string(GetLastError()));
            return false;
        }

        northstar::uwp::WriteStartupTrace("DLL: resolved Northstar host exports");
        return true;
    }

    struct App : winrt::implements<App, IFrameworkViewSource, IFrameworkView>
    {
        IFrameworkView CreateView() { return *this; }

        void Initialize(CoreApplicationView const&)
        {
            northstar::uwp::WriteStartupTrace("CoreApplication: Initialize");
        }

        void Load(hstring const&)
        {
            northstar::uwp::WriteStartupTrace("CoreApplication: Load");
        }

        int TargetAt(float x, float y) const
        {
            for (int index = 0; index < 3; ++index)
            {
                const auto& region = northstar::uwp::kDiagnosticTargets[index];
                if (x >= region.left && x <= region.right && y >= region.top && y <= region.bottom)
                    return index;
            }
            return -1;
        }

        void RefreshDiagnosticInput()
        {
            northstar::uwp::DiagnosticInputState state;
            state.northstarReady = m_northstarReady;
            state.controllerConnected = m_controllerConnected;
            state.keyboardActive = !m_keys.empty();
            state.mouseButtons = m_mouseButtons;
            state.pointerX = m_pointerX;
            state.pointerY = m_pointerY;
            state.hoverTarget = m_hoverTarget;
            state.pressedTarget = m_pressedTarget;
            state.lastClickedTarget = m_lastClickedTarget;
            m_presenter.SetDiagnosticInput(state);
        }

        void PollController()
        {
            XINPUT_STATE state{};
            const bool connected = XInputGetState(0, &state) == ERROR_SUCCESS;
            if (connected != m_controllerConnected)
            {
                m_controllerConnected = connected;
                northstar::uwp::WriteStartupTrace(
                    std::string("Input: controller ") + (connected ? "connected" : "disconnected"));
            }
            if (!connected || state.dwPacketNumber == m_controllerPacket)
                return;

            m_controllerPacket = state.dwPacketNumber;
            if (m_controllerLogCount++ < 24)
            {
                char text[256];
                std::snprintf(
                    text,
                    sizeof(text),
                    "Input: controller buttons=0x%04X lx=%.2f ly=%.2f rx=%.2f ry=%.2f lt=%.2f rt=%.2f",
                    state.Gamepad.wButtons,
                    state.Gamepad.sThumbLX / 32767.0,
                    state.Gamepad.sThumbLY / 32767.0,
                    state.Gamepad.sThumbRX / 32767.0,
                    state.Gamepad.sThumbRY / 32767.0,
                    state.Gamepad.bLeftTrigger / 255.0,
                    state.Gamepad.bRightTrigger / 255.0);
                northstar::uwp::WriteStartupTrace(text);
            }
        }

        void UpdateMouseButton(uint32_t mask, bool pressed)
        {
            if (pressed)
                m_mouseButtons |= mask;
            else
                m_mouseButtons &= ~mask;
        }

        void HandleMouseDelta(int deltaX, int deltaY)
        {
            const auto bounds = m_window.Bounds();
            if (bounds.Width > 0 && bounds.Height > 0)
            {
                m_pointerX = std::clamp(m_pointerX + static_cast<float>(deltaX / bounds.Width), 0.0f, 1.0f);
                m_pointerY = std::clamp(m_pointerY + static_cast<float>(deltaY / bounds.Height), 0.0f, 1.0f);
            }
            m_hoverTarget = TargetAt(m_pointerX, m_pointerY);
            if (m_rawMouseLogCount++ < 40)
            {
                char text[192];
                std::snprintf(
                    text,
                    sizeof(text),
                    "Input: MouseDevice delta=%d,%d normalized=%.3f,%.3f hover=%d",
                    deltaX,
                    deltaY,
                    m_pointerX,
                    m_pointerY,
                    m_hoverTarget);
                northstar::uwp::WriteStartupTrace(text);
            }
        }

        void HandlePointer(PointerEventArgs const& args, bool capture, bool release)
        {
            const auto point = args.CurrentPoint();
            const auto position = point.Position();
            const auto bounds = m_window.Bounds();
            if (bounds.Width > 0 && bounds.Height > 0)
            {
                m_pointerX = std::clamp(static_cast<float>(position.X / bounds.Width), 0.0f, 1.0f);
                m_pointerY = std::clamp(static_cast<float>(position.Y / bounds.Height), 0.0f, 1.0f);
            }

            const auto properties = point.Properties();
            UpdateMouseButton(0x01, properties.IsLeftButtonPressed());
            UpdateMouseButton(0x02, properties.IsRightButtonPressed());
            UpdateMouseButton(0x04, properties.IsMiddleButtonPressed());
            UpdateMouseButton(0x08, properties.IsXButton1Pressed());
            UpdateMouseButton(0x10, properties.IsXButton2Pressed());

            // Some Xbox pointer events expose the transition only through PointerUpdateKind.
            switch (properties.PointerUpdateKind())
            {
            case PointerUpdateKind::LeftButtonPressed: UpdateMouseButton(0x01, true); break;
            case PointerUpdateKind::LeftButtonReleased: UpdateMouseButton(0x01, false); break;
            case PointerUpdateKind::RightButtonPressed: UpdateMouseButton(0x02, true); break;
            case PointerUpdateKind::RightButtonReleased: UpdateMouseButton(0x02, false); break;
            case PointerUpdateKind::MiddleButtonPressed: UpdateMouseButton(0x04, true); break;
            case PointerUpdateKind::MiddleButtonReleased: UpdateMouseButton(0x04, false); break;
            case PointerUpdateKind::XButton1Pressed: UpdateMouseButton(0x08, true); break;
            case PointerUpdateKind::XButton1Released: UpdateMouseButton(0x08, false); break;
            case PointerUpdateKind::XButton2Pressed: UpdateMouseButton(0x10, true); break;
            case PointerUpdateKind::XButton2Released: UpdateMouseButton(0x10, false); break;
            default: break;
            }

            m_hoverTarget = TargetAt(m_pointerX, m_pointerY);
            if (capture && (m_mouseButtons & 0x01))
            {
                m_pressedTarget = m_hoverTarget;
                if (m_pressedTarget >= 0)
                {
                    char text[160];
                    std::snprintf(text, sizeof(text), "UI: target %d pressed at %.3f,%.3f", m_pressedTarget + 1, m_pointerX, m_pointerY);
                    northstar::uwp::WriteStartupTrace(text);
                }
            }
            if (release && properties.PointerUpdateKind() == PointerUpdateKind::LeftButtonReleased && m_pressedTarget >= 0)
            {
                if (m_hoverTarget == m_pressedTarget)
                {
                    m_lastClickedTarget = m_pressedTarget;
                    northstar::uwp::WriteStartupTrace("UI: target " + std::to_string(m_lastClickedTarget + 1) + " clicked");
                }
                else
                {
                    northstar::uwp::WriteStartupTrace("UI: target " + std::to_string(m_pressedTarget + 1) + " click cancelled outside target");
                }
                m_pressedTarget = -1;
            }

            if (capture)
                m_window.SetPointerCapture();
            else if (release && m_mouseButtons == 0)
                m_window.ReleasePointerCapture();

            if (m_pointerLogCount++ < 40)
            {
                char text[256];
                std::snprintf(
                    text,
                    sizeof(text),
                    "Input: pointer x=%.1f y=%.1f normalized=%.3f,%.3f buttons=0x%02X hover=%d pressed=%d last=%d",
                    position.X,
                    position.Y,
                    m_pointerX,
                    m_pointerY,
                    m_mouseButtons,
                    m_hoverTarget,
                    m_pressedTarget,
                    m_lastClickedTarget);
                northstar::uwp::WriteStartupTrace(text);
            }
        }

        void HandleKey(VirtualKey key, CorePhysicalKeyStatus const& status, bool down)
        {
            const int numericKey = static_cast<int>(key);
            if (down)
                m_keys.insert(numericKey);
            else
                m_keys.erase(numericKey);

            if (m_keyboardLogCount++ < 40)
            {
                char text[160];
                std::snprintf(
                    text,
                    sizeof(text),
                    "Input: key vk=%d down=%u scan=%u extended=%u repeat=%u",
                    numericKey,
                    down ? 1U : 0U,
                    status.ScanCode,
                    status.IsExtendedKey ? 1U : 0U,
                    status.RepeatCount);
                northstar::uwp::WriteStartupTrace(text);
            }
        }

        void Run()
        {
            northstar::uwp::WriteStartupTrace("CoreApplication: Run entered");
            CoreWindow window = CoreWindow::GetForCurrentThread();

            northstar::uwp::WriteStartupTrace("Window: before Activate");
            window.Activate();
            northstar::uwp::WriteStartupTrace("Window: after Activate");

#ifndef NORTHSTAR_UWP_HOST_ONLY
            if (!LoadNorthstar())
            {
                CoreApplication::Exit();
                return;
            }

            northstar::uwp::WriteStartupTrace("Northstar: before NorthstarUwpHostInitialise");
            const bool started = InitialiseNorthstarModule();
            northstar::uwp::WriteStartupTrace(
                std::string("Northstar: after NorthstarUwpHostInitialise, started=") + (started ? "true" : "false"));
            if (!started)
            {
                // Do not continue with a partially initialized module after an SEH/failure.
                CoreApplication::Exit();
                return;
            }
            m_northstarReady = true;
#else
            northstar::uwp::WriteStartupTrace("Host-only: NorthstarDLL loading and game hooks skipped");
#endif

            northstar::uwp::WriteStartupTrace("Graphics: before D3D11 device and CoreWindow swapchain creation");
            HRESULT graphicsResult = m_presenter.Initialise(window);
            if (FAILED(graphicsResult))
            {
                northstar::uwp::WriteStartupTrace("Graphics: initialization failed, hr=" + HResultText(graphicsResult));
                CoreApplication::Exit();
                return;
            }
            northstar::uwp::WriteStartupTrace("Graphics: D3D11 device and CoreWindow swapchain created");
            northstar::uwp::WriteStartupTrace(
                std::string("Launcher: storage=ready northstar=") + (m_northstarReady ? "ready" : "host-only") +
                " auth=not-checked graphics=ready");

            CoreDispatcher dispatcher = window.Dispatcher();
            northstar::uwp::WriteStartupTrace("Window: entering frame presentation loop");
            bool firstFrame = true;
            while (!m_quit)
            {
                dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
                if (m_quit)
                    break;

                PollController();
                RefreshDiagnosticInput();
                graphicsResult = m_presenter.Present();
                if (FAILED(graphicsResult))
                {
                    northstar::uwp::WriteStartupTrace("Graphics: Present failed, hr=" + HResultText(graphicsResult));
                    CoreApplication::Exit();
                    return;
                }
                if (firstFrame)
                {
                    firstFrame = false;
                    northstar::uwp::WriteStartupTrace("Graphics: first frame presented");
                }
            }
            northstar::uwp::WriteStartupTrace("Window: frame presentation loop exited");
        }

        void Uninitialize()
        {
            northstar::uwp::WriteStartupTrace("CoreApplication: Uninitialize");
            if (s_clearContext)
                s_clearContext();
            if (s_clearDevice)
                s_clearDevice();
            northstar::uwp::WriteStartupTrace("Northstar: D3D cleanup completed");
        }

        void OnDisplayInformationChanged(DisplayInformation const&, IInspectable const&) {}

        // Required by IFrameworkView
        void SetWindow(CoreWindow const& window)
        {
            northstar::uwp::WriteStartupTrace("Window: SetWindow");
            m_window = window;
            try
            {
                m_mouseDevice = MouseDevice::GetForCurrentView();
                if (m_mouseDevice)
                {
                    m_mouseDevice.MouseMoved([this](MouseDevice const&, MouseEventArgs const& args) {
                        const auto delta = args.MouseDelta();
                        HandleMouseDelta(delta.X, delta.Y);
                    });
                    northstar::uwp::WriteStartupTrace("Input: MouseDevice raw delta hooks installed");
                }
            }
            catch (const winrt::hresult_error& error)
            {
                northstar::uwp::WriteStartupTrace("Input: MouseDevice initialization failed, hr=" + HResultText(error.code()));
            }
            window.KeyDown([this](CoreWindow const&, KeyEventArgs const& args) {
                HandleKey(args.VirtualKey(), args.KeyStatus(), true);
                if (args.VirtualKey() == VirtualKey::Escape)
                {
                    m_quit = true;
                    CoreApplication::Exit();
                }
            });
            window.KeyUp([this](CoreWindow const&, KeyEventArgs const& args) {
                HandleKey(args.VirtualKey(), args.KeyStatus(), false);
            });
            window.CharacterReceived([this](CoreWindow const&, CharacterReceivedEventArgs const& args) {
                if (m_keyboardLogCount++ < 40)
                    northstar::uwp::WriteStartupTrace("Input: character code=" + std::to_string(args.KeyCode()));
            });
            window.PointerMoved([this](CoreWindow const&, PointerEventArgs const& args) { HandlePointer(args, false, false); });
            window.PointerPressed([this](CoreWindow const&, PointerEventArgs const& args) { HandlePointer(args, true, false); });
            window.PointerReleased([this](CoreWindow const&, PointerEventArgs const& args) { HandlePointer(args, false, true); });
            window.PointerWheelChanged([this](CoreWindow const&, PointerEventArgs const& args) {
                if (m_pointerLogCount++ >= 40)
                    return;
                const auto properties = args.CurrentPoint().Properties();
                northstar::uwp::WriteStartupTrace(
                    "Input: wheel delta=" + std::to_string(properties.MouseWheelDelta()) +
                    (properties.IsHorizontalMouseWheel() ? " horizontal" : " vertical"));
            });
            window.PointerCaptureLost([this](CoreWindow const&, PointerEventArgs const&) { m_mouseButtons = 0; m_pressedTarget = -1; m_hoverTarget = -1; });
            window.Activated([this](CoreWindow const&, WindowActivatedEventArgs const& args) {
                if (args.WindowActivationState() == CoreWindowActivationState::Deactivated)
                {
                    m_keys.clear();
                    m_mouseButtons = 0;
                    m_pressedTarget = -1;
                    m_hoverTarget = -1;
                }
            });
            window.VisibilityChanged([this](CoreWindow const&, VisibilityChangedEventArgs const& args) {
                if (!args.Visible())
                {
                    m_keys.clear();
                    m_mouseButtons = 0;
                    m_pressedTarget = -1;
                    m_hoverTarget = -1;
                }
            });
            window.Closed([this](CoreWindow const&, CoreWindowEventArgs const&) { m_quit = true; });
            northstar::uwp::WriteStartupTrace("Input: CoreWindow keyboard and native pointer hooks installed");
        }

        northstar::uwp::FramePresenter m_presenter;
        CoreWindow m_window{nullptr};
        MouseDevice m_mouseDevice{nullptr};
        std::set<int> m_keys;
        uint32_t m_mouseButtons = 0;
        float m_pointerX = 0.5f;
        float m_pointerY = 0.5f;
        int m_hoverTarget = -1;
        int m_pressedTarget = -1;
        int m_lastClickedTarget = -1;
        bool m_controllerConnected = false;
        bool m_northstarReady = false;
        uint32_t m_controllerPacket = 0;
        int m_controllerLogCount = 0;
        int m_pointerLogCount = 0;
        int m_rawMouseLogCount = 0;
        int m_keyboardLogCount = 0;
        bool m_quit = false;
    };
}

int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // CoreApplication requires an MTA on Xbox Dev Mode; STA fails with RPC_E_WRONG_THREAD (0x80010106).
    // ApplicationData/WinRT tracing still runs after apartment initialization.
    winrt::init_apartment();
    SetUnhandledExceptionFilter(northstar::uwp::ForwardUnhandledException);
    northstar::uwp::WriteStartupTrace("wWinMain: entered");

    northstar::uwp::WriteStartupTrace("CoreApplication: before Run");
    CoreApplication::Run(App());
    northstar::uwp::WriteStartupTrace("CoreApplication: after Run");

    winrt::uninit_apartment();
    return 0;
}

#else
// Desktop stub - not used in UWP build
int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { return 0; }
#endif
