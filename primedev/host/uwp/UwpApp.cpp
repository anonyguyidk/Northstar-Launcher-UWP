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

// Host ABI declarations (from d3d11_device_provider.h)
extern "C" __declspec(dllimport) void NorthstarUwpHostTraceEntryPoint();
extern "C" __declspec(dllimport) bool NorthstarUwpHostBootstrapStorage();
extern "C" __declspec(dllimport) bool NorthstarUwpHostInitialise();
extern "C" __declspec(dllimport) void NorthstarUwpHostClearD3D11Device();
extern "C" __declspec(dllimport) void NorthstarUwpHostClearD3D11DeviceContext();

using namespace winrt;
using namespace Windows::ApplicationModel::Core;
using namespace Windows::UI::Core;
using namespace Windows::Foundation;
using namespace Windows::Graphics::Display;
using namespace Windows::System;

namespace
{
    struct App : implements<App, IFrameworkViewSource, IFrameworkView>
    {
        IFrameworkView CreateView() { return *this; }

        void Initialize(CoreApplicationView const&)
        {
            // Bootstrap storage before any Northstar path resolution
            NorthstarUwpHostBootstrapStorage();
        }

        void Load(hstring const&) {}

        void Run()
        {
            // Initialise Northstar in-process
            if (!NorthstarUwpHostInitialise())
            {
                // Already initialised or failed
            }

            CoreWindow window = CoreWindow::GetForCurrentThread();
            window.Activate();

            CoreDispatcher dispatcher = window.Dispatcher();
            dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessUntilQuit);
        }

        void Uninitialize()
        {
            // Clean up Northstar D3D resources
            NorthstarUwpHostClearD3D11DeviceContext();
            NorthstarUwpHostClearD3D11Device();
        }

        void OnWindowCreated(CoreWindow const& window)
        {
            window.KeyDown([](CoreWindow const&, KeyEventArgs const& args) {
                if (args.VirtualKey() == VirtualKey::Escape)
                {
                    CoreApplication::Exit();
                }
            });
        }

        void OnDisplayInformationChanged(DisplayInformation const&, IInspectable const&) {}

        // Required by IFrameworkView
        void SetWindow(CoreWindow const&) {}
    };
}

int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // First statement: prove that the Xbox UWP process reached its executable entry point.
    NorthstarUwpHostTraceEntryPoint();

    // Initialize WinRT apartment
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    // Run the UWP app
    CoreApplication::Run(App());

    winrt::uninit_apartment();
    return 0;
}

#else
// Desktop stub - not used in UWP build
int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { return 0; }
#endif
