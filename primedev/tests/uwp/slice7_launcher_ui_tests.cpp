// Slice 7 isolated tests for the production launcher interaction model.
#include "../../host/uwp/UwpLauncherUI.h"

#include <cstdio>
#include <string>

using northstar::uwp::kLauncherControlCount;
using northstar::uwp::kLauncherControls;
using northstar::uwp::LauncherAction;
using northstar::uwp::LauncherControlAt;
using northstar::uwp::LauncherUiModel;
using northstar::uwp::MouseFrameState;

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
		else
		{
			frame.pointerX = 0.2f;
			frame.pointerY = 0.1f;
		}
		frame.leftPressed = pressed;
		frame.leftReleased = released;
		frame.buttons = pressed ? 0x01U : 0x00U;
		return frame;
	}
}

#define TEST(name) \
	do \
	{ \
		std::printf("TEST: %s ... ", name); \
		std::fflush(stdout); \
		bool ok = true;

#define ASSERT(expression) \
	do \
	{ \
		if (!(expression)) \
		{ \
			ok = false; \
			std::printf("\n  FAILED: %s\n", #expression); \
		} \
	} while (0)

#define END_TEST() \
	if (ok) \
	{ \
		++testsPassed; \
		std::printf("OK\n"); \
	} \
	else \
	{ \
		++testsFailed; \
	} \
	} while (0)

int main()
{
	TEST("default launcher has storage focus and a locked launch gate")
	{
		LauncherUiModel ui;
		ASSERT(ui.State().focusedControl == 0);
		ASSERT(ui.State().hoverControl == -1);
		ASSERT(!ui.State().LaunchAvailable());
		ASSERT(ui.ConfirmFocused() == LauncherAction::ConfigureStorage);
	}
	END_TEST();

	TEST("directional navigation wraps through all launcher controls")
	{
		LauncherUiModel ui;
		ui.Navigate(1);
		ASSERT(ui.State().focusedControl == 1);
		ui.Navigate(1);
		ASSERT(ui.State().focusedControl == 2);
		ui.Navigate(1);
		ASSERT(ui.State().focusedControl == 0);
		ui.Navigate(-1);
		ASSERT(ui.State().focusedControl == 2);
		ui.Navigate(0);
		ASSERT(ui.State().focusedControl == 2);
	}
	END_TEST();

	TEST("confirm maps focus to decoupled launcher actions")
	{
		LauncherUiModel ui;
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::LaunchNorthstar);
		ui.Navigate(1);
		ASSERT(ui.ConfirmFocused() == LauncherAction::RunDiagnostics);
	}
	END_TEST();

	TEST("all control centers hit-test and outside space does not")
	{
		for (uint32_t index = 0; index < kLauncherControlCount; ++index)
		{
			const auto& region = kLauncherControls[index];
			ASSERT(LauncherControlAt((region.left + region.right) * 0.5f, (region.top + region.bottom) * 0.5f) ==
				static_cast<int>(index));
		}
		ASSERT(LauncherControlAt(0.1f, 0.1f) == -1);
	}
	END_TEST();

	TEST("mouse hover is independent of controller keyboard focus")
	{
		LauncherUiModel ui;
		ui.Navigate(1);
		ui.ApplyMouse(MouseAt(2));
		ASSERT(ui.State().focusedControl == 1);
		ASSERT(ui.State().hoverControl == 2);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("direct click sets focus and emits one action")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(2, true));
		ASSERT(ui.State().focusedControl == 2);
		ASSERT(ui.State().pressedControl == 2);
		ASSERT(ui.TakeAction() == LauncherAction::None);
		ui.ApplyMouse(MouseAt(2, false, true));
		ASSERT(ui.State().pressedControl == -1);
		ASSERT(ui.TakeAction() == LauncherAction::RunDiagnostics);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("press and release in one low-latency frame still click")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(0, true, true));
		ASSERT(ui.State().focusedControl == 0);
		ASSERT(ui.TakeAction() == LauncherAction::ConfigureStorage);
	}
	END_TEST();

	TEST("dragging off a control cancels its click")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(0, true));
		ui.ApplyMouse(MouseAt(1, false, true));
		ASSERT(ui.State().pressedControl == -1);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("gated launch remains focusable and reports its action")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(1, true, true));
		ASSERT(!ui.State().LaunchAvailable());
		ASSERT(ui.TakeAction() == LauncherAction::LaunchNorthstar);
	}
	END_TEST();

	TEST("storage and DLL readiness jointly open the launch gate")
	{
		LauncherUiModel ui;
		ui.SetHostStatus(true, false, true);
		ASSERT(!ui.State().LaunchAvailable());
		ui.SetHostStatus(true, true, false);
		ASSERT(ui.State().LaunchAvailable());
		ASSERT(ui.State().storageReady);
		ASSERT(ui.State().northstarReady);
	}
	END_TEST();

	TEST("capture loss clears pressed hover and pending activation")
	{
		LauncherUiModel ui;
		ui.ApplyMouse(MouseAt(2, true, true));
		ui.ResetMouseButtons();
		ASSERT(ui.State().hoverControl == -1);
		ASSERT(ui.State().pressedControl == -1);
		ASSERT(ui.State().mouse.buttons == 0);
		ASSERT(ui.TakeAction() == LauncherAction::None);
	}
	END_TEST();

	TEST("status text and input readiness remain renderer-only state")
	{
		LauncherUiModel ui;
		ui.SetInputStatus(true, true);
		ui.SetStatus("DIAGNOSTICS READY");
		ASSERT(ui.State().controllerConnected);
		ASSERT(ui.State().keyboardActive);
		ASSERT(ui.State().statusMessage == "DIAGNOSTICS READY");
	}
	END_TEST();

	std::printf("\n=== SUMMARY ===\nPassed: %d\nFailed: %d\n", testsPassed, testsFailed);
	return testsFailed == 0 ? 0 : 1;
}
