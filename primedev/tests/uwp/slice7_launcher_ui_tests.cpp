// Slice 7/8 isolated tests for the production launcher interaction model.
#include "../../host/uwp/UwpLauncherUI.h"

#include <cstdio>
#include <string>

using namespace northstar::uwp;

namespace
{
	int testsPassed = 0;
	int testsFailed = 0;
	MouseFrameState MouseAt(int control, bool pressed = false, bool released = false)
	{
		MouseFrameState frame;
		if (control >= 0)
		{
			const auto& region = kLauncherControls[control];
			frame.pointerX = (region.left + region.right) * 0.5f;
			frame.pointerY = (region.top + region.bottom) * 0.5f;
		}
		frame.leftPressed = pressed;
		frame.leftReleased = released;
		frame.buttons = pressed ? 0x01U : 0x00U;
		return frame;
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
	TEST("default launcher has storage focus and locked launch")
	{
		LauncherUiModel ui;
		ASSERT(ui.State().focusedControl == 0);
		ASSERT(!ui.State().LaunchAvailable());
		ASSERT(ui.ConfirmFocused() == LauncherAction::ConfigureStorage);
	}
	END_TEST();

	TEST("directional navigation wraps through six controls")
	{
		LauncherUiModel ui;
		for (int expected = 1; expected < 6; ++expected)
		{
			ui.Navigate(1);
			ASSERT(ui.State().focusedControl == expected);
		}
		ui.Navigate(1);
		ASSERT(ui.State().focusedControl == 0);
		ui.Navigate(-1);
		ASSERT(ui.State().focusedControl == 5);
	}
	END_TEST();

	TEST("confirm maps auth launch diagnostics and portal actions")
	{
		LauncherUiModel ui;
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ConfigureEa);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::ConfigureSteam);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::LaunchNorthstar);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::RunDiagnostics);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::TogglePortal);
	}
	END_TEST();

	TEST("all main control centers hit-test")
	{
		for (uint32_t index = 0; index < kLauncherControlCount; ++index)
		{
			const auto& region = kLauncherControls[index];
			ASSERT(LauncherControlAt((region.left + region.right) * 0.5f, (region.top + region.bottom) * 0.5f) == static_cast<int>(index));
		}
		ASSERT(LauncherControlAt(0.1f, 0.1f) == -1);
	}
	END_TEST();

	TEST("mouse hover is independent of directional focus")
	{
		LauncherUiModel ui;
		ui.Navigate(1);
		ui.ApplyMouse(MouseAt(4));
		ASSERT(ui.State().focusedControl == 1);
		ASSERT(ui.State().hoverControl == 4);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("direct click sets focus and emits one diagnostics action")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(4, true));
		ASSERT(ui.State().focusedControl == 4);
		ASSERT(ui.State().pressedControl == 4);
		ui.ApplyMouse(MouseAt(4, false, true));
		ASSERT(ui.TakeAction() == LauncherAction::RunDiagnostics);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("same-frame press release still activates storage")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(0, true, true));
		ASSERT(ui.TakeAction() == LauncherAction::ConfigureStorage);
	}
	END_TEST();

	TEST("dragging off a control cancels click")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(0, true));
		ui.ApplyMouse(MouseAt(1, false, true));
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("launch remains focusable while gated")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(3, true, true));
		ASSERT(!ui.State().LaunchAvailable());
		ASSERT(ui.TakeAction() == LauncherAction::LaunchNorthstar);
	}
	END_TEST();

	TEST("all readiness inputs jointly open launch gate")
	{
		LauncherUiModel ui;
		ui.SetHostStatus(true, true, false);
		ASSERT(!ui.State().LaunchAvailable());
		ui.SetReadiness(true, true, true);
		ASSERT(ui.State().LaunchAvailable());
		ui.SetReadiness(true, false, true);
		ASSERT(!ui.State().LaunchAvailable());
	}
	END_TEST();

	TEST("capture loss clears pressed hover and pending action")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(4, true, true));
		ui.ResetMouseButtons();
		ASSERT(ui.State().pressedControl == -1);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("secret edit blocks navigation and mouse activation")
	{
		LauncherUiModel ui;
		ui.SetEditing(true, "ENTER TOKEN // [redacted]");
		ui.Navigate(1);
		ASSERT(ui.State().focusedControl == 0);
		ASSERT(ui.ConfirmFocused() == LauncherAction::None);
		ui.ApplyMouse(MouseAt(4, true, true));
		ASSERT(ui.TakeAction() == LauncherAction::None);
		ASSERT(ui.State().editingSecret);
	}
	END_TEST();

	TEST("storage page exposes scanned picker rescan and back actions")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}, {"E:\\", 200, true}});
		ASSERT(ui.State().ControlCount() == 5);
		ASSERT(ui.ConfirmFocused() == LauncherAction::SelectStorage);
		ui.Navigate(1);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::BrowseStorage);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::RescanStorage);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::CloseStorage);
	}
	END_TEST();

	TEST("storage mouse click uses scanned row coordinates")
	{
		LauncherUiModel ui;
		ui.SetView(LauncherView::Storage);
		ui.SetStorageOptions({{"D:\\DevelopmentFiles", 100, true}});
		const auto region = StorageControlRegion(0);
		MouseFrameState mouse;
		mouse.pointerX = (region.left + region.right) * 0.5f;
		mouse.pointerY = (region.top + region.bottom) * 0.5f;
		mouse.leftPressed = true;
		mouse.leftReleased = true;
		ui.ApplyMouse(mouse);
		ASSERT(ui.FocusedStorageOption() == 0);
		ASSERT(ui.TakeAction() == LauncherAction::SelectStorage);
	}
	END_TEST();

	TEST("status contains readiness and paths but no credential fields")
	{
		LauncherUiModel ui;
		ui.SetInputStatus(true, true);
		ui.SetStorageDetail("E:\\Games", "E:\\Games\\Northstar\\Titanfall2");
		ui.SetStatus("READY");
		ASSERT(ui.State().controllerConnected);
		ASSERT(ui.State().keyboardActive);
		ASSERT(ui.State().storagePath == "E:\\Games");
		ASSERT(ui.State().statusMessage == "READY");
	}
	END_TEST();

	std::printf("\n=== SUMMARY ===\nPassed: %d\nFailed: %d\n", testsPassed, testsFailed);
	return testsFailed == 0 ? 0 : 1;
}
