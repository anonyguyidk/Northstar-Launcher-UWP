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

#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

#include "UwpStartupTrace.h"

#include <string>

using namespace winrt;
using namespace Windows::ApplicationModel::Core;
using namespace Windows::UI::Core;
using namespace Windows::Foundation;
using namespace Windows::Graphics::Display;
using namespace Windows::System;

namespace
{
    using InitialiseFn = bool (*)();
    using ClearDeviceFn = void (*)();

    HMODULE s_northstarModule = nullptr;
    InitialiseFn s_initialise = nullptr;
    ClearDeviceFn s_clearDevice = nullptr;
    ClearDeviceFn s_clearContext = nullptr;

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

    struct App : implements<App, IFrameworkViewSource, IFrameworkView>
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
#else
            northstar::uwp::WriteStartupTrace("Host-only: NorthstarDLL loading and game hooks skipped");
#endif

            CoreDispatcher dispatcher = window.Dispatcher();
            northstar::uwp::WriteStartupTrace("Window: before ProcessEvents(ProcessUntilQuit)");
            dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessUntilQuit);
            northstar::uwp::WriteStartupTrace("Window: after ProcessEvents(ProcessUntilQuit)");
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

        void OnWindowCreated(CoreWindow const& window)
        {
            northstar::uwp::WriteStartupTrace("Window: OnWindowCreated");
            window.KeyDown([](CoreWindow const&, KeyEventArgs const& args) {
                if (args.VirtualKey() == VirtualKey::Escape)
                {
                    CoreApplication::Exit();
                }
            });
        }

        void OnDisplayInformationChanged(DisplayInformation const&, IInspectable const&) {}

        // Required by IFrameworkView
        void SetWindow(CoreWindow const&)
        {
            northstar::uwp::WriteStartupTrace("Window: SetWindow");
        }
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
