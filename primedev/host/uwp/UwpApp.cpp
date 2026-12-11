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
using winrt::Windows::UI::Core::SystemNavigationManager;
using winrt::Windows::UI::Core::BackRequestedEventArgs;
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

        void HandleAction(northstar::uwp::LauncherAction action)
        {
            using northstar::uwp::LauncherAction;
            switch (action)
            {
            case LauncherAction::ConfigureStorage:
                m_ui.SetStatus("STORAGE PICKER ARRIVES IN SLICE 8. NO DIRECTORY SELECTED.");
                northstar::uwp::WriteStartupTrace("UI: storage configuration requested; Slice 8 picker/drive scanner pending");
                break;
            case LauncherAction::LaunchNorthstar:
                if (!m_storageReady)
                {
                    m_ui.SetStatus("LAUNCH LOCKED: CONFIGURE GAME STORAGE FIRST.");
                    northstar::uwp::WriteStartupTrace("UI: Northstar launch blocked; game storage is not configured");
                }
                else if (!m_northstarReady)
                {
                    m_ui.SetStatus("LAUNCH LOCKED: NORTHSTARDLL.DLL IS NOT READY.");
                    northstar::uwp::WriteStartupTrace("UI: Northstar launch blocked; NorthstarDLL.dll is not ready");
                }
                else
                {
                    m_ui.SetStatus("NORTHSTAR RUNTIME READY. LAUNCH REQUEST RECORDED.");
                    northstar::uwp::WriteStartupTrace("UI: gated Northstar launch requested; storage and DLL ready");
                }
                break;
            case LauncherAction::RunDiagnostics:
            {
                m_ui.SetStatus("DIAGNOSTICS WRITTEN TO LOCALSTATE. INPUT ROUTES ACTIVE.");
                char text[320];
                std::snprintf(
                    text,
                    sizeof(text),
                    "UI: diagnostic trigger storage=%s northstar=%s controller=%s keyboard=%s cursor=%.3f,%.3f",
                    m_storageReady ? "ready" : "not-configured",
                    m_northstarReady ? "ready" : "not-ready",
                    m_controllerConnected ? "connected" : "disconnected",
                    !m_keys.empty() ? "active" : "idle",
                    m_ui.State().mouse.pointerX,
                    m_ui.State().mouse.pointerY);
                northstar::uwp::WriteStartupTrace(text);
                break;
            }
            case LauncherAction::None:
            default: break;
            }
        }

        void ConsumeMouseFrame()
        {
            m_ui.ApplyMouse(m_mouseInput.ConsumeFrame());
            const auto action = m_ui.TakeAction();
            if (action != northstar::uwp::LauncherAction::None)
                HandleAction(action);
        }

        void SyncLauncherState()
        {
            m_ui.SetHostStatus(m_storageReady, m_northstarReady, !m_northstarReady);
            m_ui.SetInputStatus(m_controllerConnected, !m_keys.empty());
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
            if (!connected)
            {
                m_controllerDirection = 0;
                m_controllerA = false;
                return;
            }

            if (state.dwPacketNumber != m_controllerPacket)
            {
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

            const auto& gamepad = state.Gamepad;
            const bool aDown = (gamepad.wButtons & XINPUT_GAMEPAD_A) != 0;
            if (aDown && !m_controllerA)
                HandleAction(m_ui.ConfirmFocused());
            m_controllerA = aDown;

            const bool up = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0 || gamepad.sThumbLY > 24576;
            const bool down = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0 || gamepad.sThumbLY < -24576;
            const bool left = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0 || gamepad.sThumbLX < -24576;
            const bool right = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0 || gamepad.sThumbLX > 24576;
            const int direction = up ? -1 : (down ? 1 : (left ? -1 : (right ? 1 : 0)));
            const ULONGLONG now = GetTickCount64();
            if (direction != m_controllerDirection)
            {
                m_controllerDirection = direction;
                if (direction != 0)
                    m_ui.Navigate(direction);
                m_controllerNextRepeat = now + 350;
            }
            else if (direction != 0 && now >= m_controllerNextRepeat)
            {
                m_ui.Navigate(direction);
                m_controllerNextRepeat = now + 100;
            }

            // B is handled through SystemNavigationManager below, matching
            // Cemu-UWP: do not let the Xbox shell navigate away and suspend us.
        }

        void HandleMouseDelta(int deltaX, int deltaY)
        {
            const auto bounds = m_window.Bounds();
            m_mouseInput.RelativeDelta(deltaX, deltaY, bounds.Width, bounds.Height);
        }

        void HandlePointer(PointerEventArgs const& args, bool capture, bool release)
        {
            const auto point = args.CurrentPoint();
            const auto position = point.Position();
            const auto bounds = m_window.Bounds();
            m_mouseInput.AbsolutePosition(position.X, position.Y, bounds.Width, bounds.Height);

            const auto properties = point.Properties();
            m_mouseInput.SetButton(0x01, properties.IsLeftButtonPressed());
            m_mouseInput.SetButton(0x02, properties.IsRightButtonPressed());
            m_mouseInput.SetButton(0x04, properties.IsMiddleButtonPressed());
            m_mouseInput.SetButton(0x08, properties.IsXButton1Pressed());
            m_mouseInput.SetButton(0x10, properties.IsXButton2Pressed());

            // Some Xbox pointer events expose the transition only through PointerUpdateKind.
            switch (properties.PointerUpdateKind())
            {
            case PointerUpdateKind::LeftButtonPressed: m_mouseInput.SetButton(0x01, true); break;
            case PointerUpdateKind::LeftButtonReleased: m_mouseInput.SetButton(0x01, false); break;
            case PointerUpdateKind::RightButtonPressed: m_mouseInput.SetButton(0x02, true); break;
            case PointerUpdateKind::RightButtonReleased: m_mouseInput.SetButton(0x02, false); break;
            case PointerUpdateKind::MiddleButtonPressed: m_mouseInput.SetButton(0x04, true); break;
            case PointerUpdateKind::MiddleButtonReleased: m_mouseInput.SetButton(0x04, false); break;
            case PointerUpdateKind::XButton1Pressed: m_mouseInput.SetButton(0x08, true); break;
            case PointerUpdateKind::XButton1Released: m_mouseInput.SetButton(0x08, false); break;
            case PointerUpdateKind::XButton2Pressed: m_mouseInput.SetButton(0x10, true); break;
            case PointerUpdateKind::XButton2Released: m_mouseInput.SetButton(0x10, false); break;
            default: break;
            }

            if (capture)
                m_window.SetPointerCapture();
            else if (release && m_mouseInput.Buttons() == 0)
                m_window.ReleasePointerCapture();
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

            try
            {
                // Bandit Launcher UWP uses the same CoreWindow opt-out; the
                // diagnostic cursor below is rendered by FramePresenter instead.
                window.PointerCursor(nullptr);
                northstar::uwp::WriteStartupTrace("Input: CoreWindow system pointer cursor hidden");
            }
            catch (const winrt::hresult_error& error)
            {
                northstar::uwp::WriteStartupTrace(
                    "Input: hiding CoreWindow system pointer cursor failed, hr=" + HResultText(error.code()));
            }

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
                std::string("Launcher: storage=not-configured northstar=") + (m_northstarReady ? "ready" : "host-only") +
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
                // Drain each raw delta once and use this same snapshot for cursor
                // coordinates, click hit-testing, and every drawn target.
                ConsumeMouseFrame();
                SyncLauncherState();
                graphicsResult = m_presenter.Present(m_ui.State());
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
                    northstar::uwp::WriteStartupTrace(
                        "Input: MNK ready; relative MouseDevice deltas preferred, absolute pointer fallback enabled");
                }
                else
                {
                    northstar::uwp::WriteStartupTrace(
                        "Input: MouseDevice unavailable; absolute CoreWindow pointer fallback enabled");
                }
            }
            catch (const winrt::hresult_error& error)
            {
                northstar::uwp::WriteStartupTrace("Input: MouseDevice initialization failed, hr=" + HResultText(error.code()));
            }
            // Match Cemu-UWP's Xbox host: B/Back belongs to the launcher, not
            // to shell navigation that would suspend the running application.
            SystemNavigationManager::GetForCurrentView().BackRequested(
                [](IInspectable const&, BackRequestedEventArgs const& args) {
                    args.Handled(true);
                    northstar::uwp::WriteStartupTrace("Input: B/Back handled by launcher; shell suspension prevented");
                });
            window.KeyDown([this](CoreWindow const&, KeyEventArgs const& args) {
                HandleKey(args.VirtualKey(), args.KeyStatus(), true);
                switch (args.VirtualKey())
                {
                case VirtualKey::Up:
                case VirtualKey::Left: m_ui.Navigate(-1); break;
                case VirtualKey::Down:
                case VirtualKey::Right: m_ui.Navigate(1); break;
                case VirtualKey::Enter:
                    if (args.KeyStatus().RepeatCount == 1)
                        HandleAction(m_ui.ConfirmFocused());
                    break;
                case VirtualKey::Escape:
                    m_quit = true;
                    CoreApplication::Exit();
                    break;
                default: break;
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
            window.PointerCaptureLost([this](CoreWindow const&, PointerEventArgs const&) {
                m_mouseInput.ResetButtons();
                m_ui.ResetMouseButtons();
            });
            window.Activated([this](CoreWindow const&, WindowActivatedEventArgs const& args) {
                if (args.WindowActivationState() == CoreWindowActivationState::Deactivated)
                {
                    m_keys.clear();
                    m_mouseInput.ResetButtons();
                    m_ui.ResetMouseButtons();
                    m_controllerDirection = 0;
                    m_controllerA = false;
                }
            });
            window.VisibilityChanged([this](CoreWindow const&, VisibilityChangedEventArgs const& args) {
                if (!args.Visible())
                {
                    m_keys.clear();
                    m_mouseInput.ResetButtons();
                    m_ui.ResetMouseButtons();
                    m_controllerDirection = 0;
                    m_controllerA = false;
                }
            });
            window.Closed([this](CoreWindow const&, CoreWindowEventArgs const&) { m_quit = true; });
            northstar::uwp::WriteStartupTrace(
                "Input: launcher navigation ready; D-pad/stick/arrows navigate, A/Enter confirm, B/Back handled without suspension");
        }

        northstar::uwp::FramePresenter m_presenter;
        CoreWindow m_window{nullptr};
        MouseDevice m_mouseDevice{nullptr};
        northstar::uwp::MouseInput m_mouseInput;
        northstar::uwp::LauncherUiModel m_ui;
        std::set<int> m_keys;
        bool m_controllerConnected = false;
        bool m_northstarReady = false;
        bool m_storageReady = false;
        uint32_t m_controllerPacket = 0;
        int m_controllerDirection = 0;
        bool m_controllerA = false;
        ULONGLONG m_controllerNextRepeat = 0;
        int m_controllerLogCount = 0;
        int m_pointerLogCount = 0;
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
