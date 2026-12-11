// Slice 6 isolated tests for the actual production UWP mouse frame policy.
#include "../../host/uwp/UwpInput.h"

#include <cmath>
#include <cstdio>
#include <cstdint>

using northstar::uwp::DiagnosticTargetAt;
using northstar::uwp::MouseInput;

namespace
{
	int testsPassed = 0;
	int testsFailed = 0;

	bool NearlyEqual(float left, float right)
	{
		return std::fabs(left - right) < 0.0001f;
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
	TEST("cursor starts centered with coherent empty hit-test state")
	{
		MouseInput input;
		const auto frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.5f));
		ASSERT(NearlyEqual(frame.pointerY, 0.5f));
		ASSERT(frame.hoverTarget == DiagnosticTargetAt(frame.pointerX, frame.pointerY));
		ASSERT(frame.buttons == 0);
		ASSERT(frame.pressedTarget == -1);
	}
	END_TEST();

	TEST("absolute pointer seeds and remains the fallback before raw input")
	{
		MouseInput input;
		input.AbsolutePosition(200.0f, 400.0f, 1000.0f, 800.0f);
		auto frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.2f));
		ASSERT(NearlyEqual(frame.pointerY, 0.5f));
		input.AbsolutePosition(800.0f, 200.0f, 1000.0f, 800.0f);
		frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.8f));
		ASSERT(NearlyEqual(frame.pointerY, 0.25f));
	}
	END_TEST();

	TEST("relative deltas accumulate without smoothing and drain exactly once")
	{
		MouseInput input;
		input.RelativeDelta(30, -20, 1000.0f, 800.0f);
		input.RelativeDelta(20, 60, 1000.0f, 800.0f);
		auto frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.55f));
		ASSERT(NearlyEqual(frame.pointerY, 0.55f));
		frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.55f));
		ASSERT(NearlyEqual(frame.pointerY, 0.55f));
	}
	END_TEST();

	TEST("raw motion wins over later coalesced absolute pointer samples")
	{
		MouseInput input;
		input.AbsolutePosition(500.0f, 400.0f, 1000.0f, 800.0f);
		input.RelativeDelta(100, 80, 1000.0f, 800.0f);
		input.AbsolutePosition(100.0f, 100.0f, 1000.0f, 800.0f);
		const auto frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.6f));
		ASSERT(NearlyEqual(frame.pointerY, 0.6f));
	}
	END_TEST();

	TEST("raw and absolute positions clamp to the client bounds")
	{
		MouseInput input;
		input.AbsolutePosition(-100.0f, 900.0f, 1000.0f, 800.0f);
		input.RelativeDelta(-2000, 2000, 1000.0f, 800.0f);
		const auto frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.0f));
		ASSERT(NearlyEqual(frame.pointerY, 1.0f));
	}
	END_TEST();

	TEST("invalid dimensions cannot corrupt cursor coordinates")
	{
		MouseInput input;
		input.AbsolutePosition(100.0f, 100.0f, 0.0f, 800.0f);
		input.RelativeDelta(100, 100, 1000.0f, 0.0f);
		const auto frame = input.ConsumeFrame();
		ASSERT(NearlyEqual(frame.pointerX, 0.5f));
		ASSERT(NearlyEqual(frame.pointerY, 0.5f));
	}
	END_TEST();

	TEST("press and release use the same frame coordinates as hover")
	{
		MouseInput input;
		input.AbsolutePosition(180.0f, 400.0f, 1000.0f, 800.0f);
		input.SetButton(0x01, true);
		input.SetButton(0x01, false);
		const auto frame = input.ConsumeFrame();
		ASSERT(frame.leftPressed);
		ASSERT(frame.leftReleased);
		ASSERT(frame.buttons == 0);
		ASSERT(frame.hoverTarget == 0);
		ASSERT(frame.clickedTarget == frame.hoverTarget);
		ASSERT(frame.lastClickedTarget == 0);
		ASSERT(frame.pressedTarget == -1);
	}
	END_TEST();

	TEST("release outside cancels against the presented frame hit-test")
	{
		MouseInput input;
		input.AbsolutePosition(180.0f, 400.0f, 1000.0f, 800.0f);
		input.SetButton(0x01, true);
		auto frame = input.ConsumeFrame();
		ASSERT(frame.pressedTarget == 0);
		input.RelativeDelta(620, 0, 1000.0f, 800.0f);
		input.AbsolutePosition(180.0f, 400.0f, 1000.0f, 800.0f); // stale coalesced sample
		input.SetButton(0x01, false);
		frame = input.ConsumeFrame();
		ASSERT(frame.hoverTarget == 2);
		ASSERT(frame.cancelledTarget == 0);
		ASSERT(frame.clickedTarget == -1);
		ASSERT(frame.pressedTarget == -1);
	}
	END_TEST();

	TEST("button edges are consumed once while non-left buttons persist")
	{
		MouseInput input;
		input.SetButton(0x01, true);
		input.SetButton(0x02, true);
		auto frame = input.ConsumeFrame();
		ASSERT(frame.leftPressed);
		ASSERT(frame.buttons == 0x03);
		ASSERT(input.Buttons() == 0x03);
		frame = input.ConsumeFrame();
		ASSERT(!frame.leftPressed);
		ASSERT(!frame.leftReleased);
		ASSERT(frame.buttons == 0x03);
		ASSERT(frame.pressedTarget == frame.hoverTarget);
	}
	END_TEST();

	TEST("capture loss clears buttons and pressed hover state")
	{
		MouseInput input;
		input.AbsolutePosition(180.0f, 400.0f, 1000.0f, 800.0f);
		input.SetButton(0x01, true);
		input.ConsumeFrame();
		input.ResetButtons();
		const auto frame = input.ConsumeFrame();
		ASSERT(frame.buttons == 0);
		ASSERT(frame.pressedTarget == -1);
		ASSERT(frame.hoverTarget == 0);
		ASSERT(!frame.leftPressed);
		ASSERT(!frame.leftReleased);
	}
	END_TEST();

	std::printf("\n=== SUMMARY ===\nPassed: %d\nFailed: %d\n", testsPassed, testsFailed);
	return testsFailed == 0 ? 0 : 1;
}
