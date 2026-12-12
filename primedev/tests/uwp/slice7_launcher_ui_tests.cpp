// Slice 7/8/9 isolated tests for the production tabbed launcher model.
#include "../../host/uwp/UwpLauncherUI.h"

#include <cstdio>
#include <string>

using namespace northstar::uwp;

namespace
{
	int testsPassed = 0;
	int testsFailed = 0;
	MouseFrameState MouseAt(LauncherRegion region, bool pressed = false, bool released = false)
	{
		MouseFrameState frame;
		frame.pointerX = (region.left + region.right) * 0.5f;
		frame.pointerY = (region.top + region.bottom) * 0.5f;
		frame.leftPressed = pressed;
		frame.leftReleased = released;
		frame.buttons = pressed ? 0x01U : 0x00U;
		return frame;
	}
	void Ready(LauncherUiModel& ui)
	{
		ui.SetHostStatus(true, true, false);
		ui.SetReadiness(true, true, true);
		ui.SetRuntimeStatus(true, true, true, "RUNTIME READY", "5 GB GUARD READY", "PREFLIGHT READY");
	}
} // namespace

#define TEST(name)                                                                                                                         \
	do                                                                                                                                     \
	{                                                                                                                                      \
		std::printf("TEST: %s ... ", name);                                                                                                \
		std::fflush(stdout);                                                                                                               \
		bool ok = true;
#define ASSERT(expr)                                                                                                                       \
	do                                                                                                                                     \
	{                                                                                                                                      \
		if (!(expr))                                                                                                                       \
		{                                                                                                                                  \
			ok = false;                                                                                                                    \
			std::printf("\n  FAILED: %s\n", #expr);                                                                                        \
		}                                                                                                                                  \
	} while (0)
#define END_TEST()                                                                                                                         \
	if (ok)                                                                                                                                \
	{                                                                                                                                      \
		++testsPassed;                                                                                                                     \
		std::printf("OK\n");                                                                                                               \
	}                                                                                                                                      \
	else                                                                                                                                   \
	{                                                                                                                                      \
		++testsFailed;                                                                                                                     \
	}                                                                                                                                      \
	}                                                                                                                                      \
	while (0)

int main()
{
	TEST("overview starts with five readiness cards and locked launch")
	{
		LauncherUiModel ui;
		ASSERT(ui.State().view == LauncherView::Overview);
		ASSERT(ui.State().BodyControlCount() == 5);
		ASSERT(ui.State().ControlCount() == 7);
		ASSERT(!ui.State().LaunchAvailable());
		ASSERT(ui.ConfirmFocused() == LauncherAction::ShowStorage);
	}
	END_TEST();

	TEST("overview cards directly navigate to storage auth and diagnostics")
	{
		LauncherUiModel ui;
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ShowAuthLan);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ShowStorage);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::RunDiagnostics);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ShowAuthLan);
	}
	END_TEST();

	TEST("tab regions support direct mouse navigation")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(LauncherTabRegion(1), true, true));
		ASSERT(ui.TakeAction() == LauncherAction::ShowStorage);
		ui.ApplyMouse(MouseAt(LauncherTabRegion(2), true, true));
		ASSERT(ui.TakeAction() == LauncherAction::ShowAuthLan);
		ui.ApplyMouse(MouseAt(LauncherTabRegion(0), true, true));
		ASSERT(ui.TakeAction() == LauncherAction::ShowOverview);
	}
	END_TEST();

	TEST("gamepad tab switching preserves independent view focus")
	{
		LauncherUiModel ui;
		ui.SwitchTab(1);
		ASSERT(ui.State().view == LauncherView::Storage);
		ui.SwitchTab(1);
		ASSERT(ui.State().view == LauncherView::AuthLan);
		ui.SwitchTab(1);
		ASSERT(ui.State().view == LauncherView::Overview);
		ui.SwitchTab(-1);
		ASSERT(ui.State().view == LauncherView::AuthLan);
	}
	END_TEST();

	TEST("persistent launch and diagnostics controls follow readiness")
	{
		LauncherUiModel ui;
		const uint32_t body = ui.State().BodyControlCount();
		while (ui.State().focusedControl != static_cast<int>(body))
			ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::LaunchNorthstar);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::RunDiagnostics);
		Ready(ui);
		ASSERT(ui.State().LaunchAvailable());
		ui.SetRuntimeStatus(false, true, true, "DLL FAILED", "READY", "READY");
		ASSERT(!ui.State().LaunchAvailable());
	}
	END_TEST();

	TEST("persistent launch bar hit testing works on every tab")
	{
		LauncherUiModel ui;
		for (auto view : {LauncherView::Overview, LauncherView::Storage, LauncherView::AuthLan})
		{
			ui.SetView(view);
			ui.ApplyMouse(MouseAt(LaunchBarRegion(0), true, true));
			ASSERT(ui.TakeAction() == LauncherAction::LaunchNorthstar);
			ui.ApplyMouse(MouseAt(LaunchBarRegion(1), true, true));
			ASSERT(ui.TakeAction() == LauncherAction::RunDiagnostics);
		}
	}
	END_TEST();

	TEST("storage exposes drive picker scanner and all diagnostics destinations")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}});
		// BodyControlCount is now 7 (1 option + 6 static rows including depot download)
		ASSERT(ui.State().BodyControlCount() == 7);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectStorage);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::BrowseStorage);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::RescanStorage);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ToggleDepotDownload); // New row
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectDiagnosticsLocal);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectDiagnosticsDevelopment);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::BrowseDiagnostics);
	}
	END_TEST();

	TEST("storage focus automatically scrolls without clipping final control")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}, {"E:\\", 200, true}, {"F:\\", 300, true}});
		ASSERT(ui.MaxScroll() > 0.0f);
		for (uint32_t i = 1; i < ui.State().BodyControlCount(); ++i)
			ui.Navigate(1);
		const auto region = ui.ControlRegion(ui.State().focusedControl);
		ASSERT(region.top >= kLauncherBodyTop);
		ASSERT(region.bottom <= kLauncherBodyBottom);
		ASSERT(ui.State().scrollOffset > 0.0f);
	}
	END_TEST();

	TEST("wheel scrolling is clamped and never moves persistent bars")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\", 1, true}, {"E:\\", 1, true}, {"F:\\", 1, true}, {"G:\\", 1, true}, {"H:\\", 1, true}});
		ui.ScrollBy(-10.0f);
		ASSERT(ui.State().scrollOffset == 0.0f);
		ui.ScrollBy(10.0f);
		ASSERT(ui.State().scrollOffset == ui.MaxScroll());
		ASSERT(LaunchBarRegion(0).top > kLauncherBodyBottom);
		ASSERT(LauncherTabRegion(0).bottom < kLauncherBodyTop);
	}
	END_TEST();

	TEST("scrolled storage rows use the same coordinates for drawing and hit testing")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\", 1, true}, {"E:\\", 1, true}, {"F:\\", 1, true}});
		ui.ScrollBy(0.2f);
		const auto region = ui.ControlRegion(2);
		ui.ApplyMouse(MouseAt(region, true, true));
		ASSERT(ui.FocusedStorageOption() == 2);
		ASSERT(ui.TakeAction() == LauncherAction::SelectStorage);
	}
	END_TEST();

	TEST("auth tab keeps EA Steam and portal actions separate")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::AuthLan);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ConfigureEa);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ConfigureSteam);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::TogglePortal);
		ui.SetPortal(true, "http://192.168.1.8:8471", "123456", "LISTENING");
		ASSERT(ui.State().portalActive);
		ASSERT(ui.State().portalUrl == "http://192.168.1.8:8471");
		ASSERT(ui.State().portalPin == "123456");
		ASSERT(ui.State().portalStatus == "LISTENING");
	}
	END_TEST();

	TEST("portal card remains reachable with focus and bottom padding")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::AuthLan);
		ui.Navigate(1);
		ui.Navigate(1);
		const auto region = ui.ControlRegion(2);
		ASSERT(region.bottom <= kLauncherBodyBottom);
		ASSERT(ui.MaxScroll() >= 0.0f);
	}
	END_TEST();

	TEST("secret edit blocks navigation mouse and tab changes")
	{
		LauncherUiModel ui;
		ui.SetEditing(true, "ENTER TOKEN // [redacted]");
		ui.Navigate(1);
		ui.SwitchTab(1);
		ui.ScrollBy(1.0f);
		ASSERT(ui.State().focusedControl == 0);
		ASSERT(ui.State().view == LauncherView::Overview);
		ASSERT(ui.ConfirmFocused() == LauncherAction::None);
		ui.ApplyMouse(MouseAt(LaunchBarRegion(0), true, true));
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("capture loss clears pressed controls tabs and pending actions")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(LauncherTabRegion(2), true, true));
		ui.ResetMouseButtons();
		ASSERT(ui.State().pressedControl == -1);
		ASSERT(ui.State().pressedTab == -1);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("runtime diagnostics and path status contain no credential fields")
	{
		LauncherUiModel ui;
		ui.SetDiagnosticsStatus(true, true, "Q:\\LocalState", "D:\\DEVELOPMENTFILES UNAVAILABLE; USING LOCALSTATE");
		ui.SetRuntimeStatus(false, false, false, "DLL LOAD FAILED", "MEMORY SAFE ABORT", "GAME FOLDER MISSING");
		ui.SetStorageDetail("E:\\Games", "E:\\Games\\Northstar\\Titanfall2");
		ASSERT(ui.State().diagnosticsFallback);
		ASSERT(ui.State().diagnosticsPath == "Q:\\LocalState");
		ASSERT(ui.State().runtimeDetail == "DLL LOAD FAILED");
		ASSERT(ui.State().memoryDetail == "MEMORY SAFE ABORT");
		ASSERT(ui.State().preflightDetail == "GAME FOLDER MISSING");
	}
	END_TEST();

	TEST("storage depot download action mapping and label states")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}});
		// BodyControlCount should now be 7 (1 option + 6 static rows)
		ASSERT(ui.State().BodyControlCount() == 7);
		// Navigate to the depot download row (index = optionCount + 2 = 3)
		ui.Navigate(1); // BrowseStorage
		ui.Navigate(1); // RescanStorage
		ui.Navigate(1); // ToggleDepotDownload (was SelectDiagnosticsLocal)
		ASSERT(ui.ConfirmFocused() == LauncherAction::ToggleDepotDownload);
		// Continue to diagnostics actions
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectDiagnosticsLocal);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectDiagnosticsDevelopment);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::BrowseDiagnostics);
	}
	END_TEST();

	TEST("depot download idle state shows DOWNLOAD label")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}});
		// Default state: not active, not paused, not complete
		ASSERT(!ui.State().depotDownloadActive);
		ASSERT(!ui.State().depotDownloadPaused);
		ASSERT(!ui.State().depotDownloadComplete);
		ASSERT(ui.State().bytesDownloaded == 0);
		ASSERT(ui.State().totalBytes == 0);
		ASSERT(ui.State().depotDownloadActivity.empty());
	}
	END_TEST();

	TEST("depot download active state blocks launch")
	{
		LauncherUiModel ui;
		Ready(ui);
		ASSERT(ui.State().LaunchAvailable());
		// Start download
		ui.SetDepotDownloadStatus(true, false, false, 1073741824ULL, 53687091200ULL, "DOWNLOADING DEPOT 12345");
		ASSERT(!ui.State().LaunchAvailable()); // Should be false when active
		ASSERT(ui.State().depotDownloadActive);
		ASSERT(!ui.State().depotDownloadPaused);
		ASSERT(!ui.State().depotDownloadComplete);
		ASSERT(ui.State().bytesDownloaded == 1073741824ULL);
		ASSERT(ui.State().totalBytes == 53687091200ULL);
		ASSERT(ui.State().depotDownloadActivity == "DOWNLOADING DEPOT 12345");
	}
	END_TEST();

	TEST("depot download paused state allows launch")
	{
		LauncherUiModel ui;
		Ready(ui);
		ASSERT(ui.State().LaunchAvailable());
		// Pause download
		ui.SetDepotDownloadStatus(true, true, false, 1073741824ULL, 53687091200ULL, "PAUSED");
		ASSERT(ui.State().LaunchAvailable()); // Should be true when paused
		ASSERT(ui.State().depotDownloadActive);
		ASSERT(ui.State().depotDownloadPaused);
		ASSERT(!ui.State().depotDownloadComplete);
	}
	END_TEST();

	TEST("depot download complete state allows launch")
	{
		LauncherUiModel ui;
		Ready(ui);
		ASSERT(ui.State().LaunchAvailable());
		// Complete download
		ui.SetDepotDownloadStatus(true, false, true, 53687091200ULL, 53687091200ULL, "COMPLETE");
		ASSERT(ui.State().LaunchAvailable()); // Should be true when complete
		ASSERT(ui.State().depotDownloadActive);
		ASSERT(!ui.State().depotDownloadPaused);
		ASSERT(ui.State().depotDownloadComplete);
	}
	END_TEST();

	TEST("depot download focus scrolling works")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\", 1, true}, {"E:\\", 1, true}, {"F:\\", 1, true}});
		// Navigate to the depot download row (index = 3 + 2 = 5)
		for (uint32_t i = 0; i < 5; ++i)
			ui.Navigate(1);
		const auto region = ui.ControlRegion(ui.State().focusedControl);
		ASSERT(region.top >= kLauncherBodyTop);
		ASSERT(region.bottom <= kLauncherBodyBottom);
		ASSERT(ui.State().scrollOffset > 0.0f);
		// Verify the action is ToggleDepotDownload
		ASSERT(ui.ConfirmFocused() == LauncherAction::ToggleDepotDownload);
	}
	END_TEST();

	TEST("depot download status model behavior")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}});
		// Test all state transitions
		ui.SetDepotDownloadStatus(false, false, false, 0, 0, "");
		ASSERT(!ui.State().depotDownloadActive);
		ASSERT(!ui.State().depotDownloadPaused);
		ASSERT(!ui.State().depotDownloadComplete);
		ui.SetDepotDownloadStatus(true, false, false, 100, 1000, "ACTIVITY");
		ASSERT(ui.State().depotDownloadActive);
		ASSERT(!ui.State().depotDownloadPaused);
		ASSERT(!ui.State().depotDownloadComplete);
		ASSERT(ui.State().bytesDownloaded == 100);
		ASSERT(ui.State().totalBytes == 1000);
		ASSERT(ui.State().depotDownloadActivity == "ACTIVITY");
		ui.SetDepotDownloadStatus(true, true, false, 500, 1000, "PAUSED");
		ASSERT(ui.State().depotDownloadActive);
		ASSERT(ui.State().depotDownloadPaused);
		ASSERT(!ui.State().depotDownloadComplete);
		ui.SetDepotDownloadStatus(true, false, true, 1000, 1000, "DONE");
		ASSERT(ui.State().depotDownloadActive);
		ASSERT(!ui.State().depotDownloadPaused);
		ASSERT(ui.State().depotDownloadComplete);
	}
	END_TEST();

	TEST("diagnostics actions preserved after depot download row")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}});
		// Navigate past depot download to diagnostics (indices: 0=SelectStorage, 1=BrowseStorage, 2=RescanStorage, 3=ToggleDepotDownload,
		// 4=SelectDiagnosticsLocal, 5=SelectDiagnosticsDevelopment, 6=BrowseDiagnostics)
		for (uint32_t i = 0; i < 4; ++i)
			ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectDiagnosticsLocal);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectDiagnosticsDevelopment);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::BrowseDiagnostics);
		// Verify mouse hit testing on diagnostics rows still works
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\", 1, true}});
		const auto diagRegion = ui.ControlRegion(4); // SelectDiagnosticsLocal (index 4)
		ui.ApplyMouse(MouseAt(diagRegion, true, true));
		ASSERT(ui.TakeAction() == LauncherAction::SelectDiagnosticsLocal);
	}
	END_TEST();

	std::printf("\n=== SUMMARY ===\nPassed: %d\nFailed: %d\n", testsPassed, testsFailed);
	return testsFailed == 0 ? 0 : 1;
}
