#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>

namespace northstar::uwp
{
	struct MouseFrameState
	{
		uint32_t buttons = 0;
		float pointerX = 0.5f;
		float pointerY = 0.5f;
		bool leftPressed = false;
		bool leftReleased = false;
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
		}

		MouseFrameState ConsumeFrame()
		{
			const std::scoped_lock lock(m_mutex);
			m_pointerX = std::clamp(m_pointerX + m_pendingX, 0.0f, 1.0f);
			m_pointerY = std::clamp(m_pointerY + m_pendingY, 0.0f, 1.0f);
			m_pendingX = 0.0f;
			m_pendingY = 0.0f;

			MouseFrameState frame;
			frame.buttons = m_buttons;
			frame.pointerX = m_pointerX;
			frame.pointerY = m_pointerY;
			frame.leftPressed = m_leftPressed;
			frame.leftReleased = m_leftReleased;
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
	};
} // namespace northstar::uwp
