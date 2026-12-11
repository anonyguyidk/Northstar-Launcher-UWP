#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>

namespace northstar::uwp
{
	struct DiagnosticTargetRegion
	{
		float left;
		float top;
		float right;
		float bottom;
	};

	inline constexpr DiagnosticTargetRegion kDiagnosticTargets[] = {
		{0.05f, 0.35f, 0.31f, 0.65f},
		{0.37f, 0.35f, 0.63f, 0.65f},
		{0.69f, 0.35f, 0.95f, 0.65f},
	};

	struct DiagnosticInputState
	{
		bool northstarReady = false;
		bool controllerConnected = false;
		bool keyboardActive = false;
		uint32_t mouseButtons = 0;
		float pointerX = 0.5f;
		float pointerY = 0.5f;
		int hoverTarget = -1;
		int pressedTarget = -1;
		int lastClickedTarget = -1;
	};

	inline int DiagnosticTargetAt(float x, float y)
	{
		for (int index = 0; index < 3; ++index)
		{
			const auto& region = kDiagnosticTargets[index];
			if (x >= region.left && x <= region.right && y >= region.top && y <= region.bottom)
				return index;
		}
		return -1;
	}

	struct MouseFrameState
	{
		uint32_t buttons = 0;
		float pointerX = 0.5f;
		float pointerY = 0.5f;
		int hoverTarget = -1;
		int pressedTarget = -1;
		int lastClickedTarget = -1;
		bool leftPressed = false;
		bool leftReleased = false;
		int clickedTarget = -1;
		int cancelledTarget = -1;
	};

	// Native MouseDevice callbacks can arrive independently of CoreWindow pointer
	// events. Accumulate their unsmoothed deltas and consume them exactly once,
	// immediately before rendering. Absolute CoreWindow positions seed the cursor
	// and remain a fallback only until the first relative delta arrives.
	class MouseInput
	{
	public:
		void AbsolutePosition(float x, float y, float windowWidth, float windowHeight)
		{
			if (windowWidth <= 0.0f || windowHeight <= 0.0f)
				return;

			const std::scoped_lock lock(m_mutex);
			if (m_rawSeen)
				return;

			m_pointerX = std::clamp(x / windowWidth, 0.0f, 1.0f);
			m_pointerY = std::clamp(y / windowHeight, 0.0f, 1.0f);
		}

		void RelativeDelta(int deltaX, int deltaY, float windowWidth, float windowHeight)
		{
			if (windowWidth <= 0.0f || windowHeight <= 0.0f)
				return;

			const std::scoped_lock lock(m_mutex);
			m_rawSeen = true;
			m_pendingX += deltaX / windowWidth;
			m_pendingY += deltaY / windowHeight;
		}

		void SetButton(uint32_t mask, bool pressed)
		{
			const std::scoped_lock lock(m_mutex);
			SetButtonLocked(mask, pressed);
		}

		uint32_t Buttons()
		{
			const std::scoped_lock lock(m_mutex);
			return m_buttons;
		}

		void ResetButtons()
		{
			const std::scoped_lock lock(m_mutex);
			m_buttons = 0;
			m_leftPressed = false;
			m_leftReleased = false;
			m_pressedTarget = -1;
			m_hoverTarget = -1;
		}

		MouseFrameState ConsumeFrame()
		{
			const std::scoped_lock lock(m_mutex);
			m_pointerX = std::clamp(m_pointerX + m_pendingX, 0.0f, 1.0f);
			m_pointerY = std::clamp(m_pointerY + m_pendingY, 0.0f, 1.0f);
			m_pendingX = 0.0f;
			m_pendingY = 0.0f;
			m_hoverTarget = DiagnosticTargetAt(m_pointerX, m_pointerY);

			MouseFrameState frame;
			frame.leftPressed = m_leftPressed;
			frame.leftReleased = m_leftReleased;
			if (m_leftPressed)
				m_pressedTarget = m_hoverTarget;
			if (m_leftReleased && m_pressedTarget >= 0)
			{
				if (m_hoverTarget == m_pressedTarget)
				{
					m_lastClickedTarget = m_pressedTarget;
					frame.clickedTarget = m_pressedTarget;
				}
				else
				{
					frame.cancelledTarget = m_pressedTarget;
				}
				m_pressedTarget = -1;
			}

			frame.buttons = m_buttons;
			frame.pointerX = m_pointerX;
			frame.pointerY = m_pointerY;
			frame.hoverTarget = m_hoverTarget;
			frame.pressedTarget = m_pressedTarget;
			frame.lastClickedTarget = m_lastClickedTarget;
			m_leftPressed = false;
			m_leftReleased = false;
			return frame;
		}

	private:
		void SetButtonLocked(uint32_t mask, bool pressed)
		{
			const bool wasPressed = (m_buttons & mask) != 0;
			if (wasPressed == pressed)
				return;

			if (pressed)
				m_buttons |= mask;
			else
				m_buttons &= ~mask;

			if (mask == 0x01)
			{
				m_leftPressed |= pressed;
				m_leftReleased |= !pressed;
			}
		}

		std::mutex m_mutex;
		bool m_rawSeen = false;
		float m_pointerX = 0.5f;
		float m_pointerY = 0.5f;
		float m_pendingX = 0.0f;
		float m_pendingY = 0.0f;
		uint32_t m_buttons = 0;
		bool m_leftPressed = false;
		bool m_leftReleased = false;
		int m_hoverTarget = -1;
		int m_pressedTarget = -1;
		int m_lastClickedTarget = -1;
	};
} // namespace northstar::uwp
