#pragma once

#include "UwpInput.h"

#include <cstdint>
#include <string>
#include <utility>

namespace northstar::uwp
{
	struct LauncherRegion
	{
		float left;
		float top;
		float right;
		float bottom;
	};

	enum class LauncherAction : uint32_t
	{
		None = 0,
		ConfigureStorage,
		LaunchNorthstar,
		RunDiagnostics,
	};

	inline constexpr uint32_t kLauncherControlCount = 3;
	inline constexpr LauncherRegion kLauncherControls[kLauncherControlCount] = {
		{0.55f, 0.29f, 0.95f, 0.40f},
		{0.55f, 0.45f, 0.95f, 0.56f},
		{0.55f, 0.61f, 0.95f, 0.72f},
	};

	inline int LauncherControlAt(float x, float y)
	{
		for (uint32_t index = 0; index < kLauncherControlCount; ++index)
		{
			const auto& region = kLauncherControls[index];
			if (x >= region.left && x <= region.right && y >= region.top && y <= region.bottom)
				return static_cast<int>(index);
		}
		return -1;
	}

	struct LauncherUiState
	{
		bool storageReady = false;
		bool northstarReady = false;
		bool hostOnly = false;
		bool controllerConnected = false;
		bool keyboardActive = false;
		int focusedControl = 0;
		int hoverControl = -1;
		int pressedControl = -1;
		MouseFrameState mouse;
		std::string statusMessage = "SELECT A CONTROL. STORAGE PICKER ARRIVES IN SLICE 8.";

		bool LaunchAvailable() const { return storageReady && northstarReady; }
	};

	// Owns launcher interaction only. Northstar module loading, storage discovery,
	// diagnostics, and tracing stay behind the app's action handler.
	class LauncherUiModel
	{
	public:
		const LauncherUiState& State() const { return m_state; }

		void SetHostStatus(bool storageReady, bool northstarReady, bool hostOnly)
		{
			m_state.storageReady = storageReady;
			m_state.northstarReady = northstarReady;
			m_state.hostOnly = hostOnly;
		}

		void SetInputStatus(bool controllerConnected, bool keyboardActive)
		{
			m_state.controllerConnected = controllerConnected;
			m_state.keyboardActive = keyboardActive;
		}

		void SetStatus(std::string message) { m_state.statusMessage = std::move(message); }

		void Navigate(int delta)
		{
			if (delta == 0)
				return;
			const int direction = delta < 0 ? -1 : 1;
			const int count = static_cast<int>(kLauncherControlCount);
			m_state.focusedControl = (m_state.focusedControl + direction + count) % count;
			m_state.pressedControl = -1;
		}

		LauncherAction ConfirmFocused() { return ActionForControl(m_state.focusedControl); }

		void ApplyMouse(MouseFrameState const& frame)
		{
			m_state.mouse = frame;
			m_state.hoverControl = LauncherControlAt(frame.pointerX, frame.pointerY);
			if (frame.leftPressed)
			{
				m_state.pressedControl = m_state.hoverControl;
				if (m_state.hoverControl >= 0)
					m_state.focusedControl = m_state.hoverControl;
			}
			if (frame.leftReleased && m_state.pressedControl >= 0)
			{
				if (m_state.pressedControl == m_state.hoverControl)
					m_pendingAction = ActionForControl(m_state.pressedControl);
				m_state.pressedControl = -1;
			}
		}

		LauncherAction TakeAction()
		{
			const LauncherAction action = m_pendingAction;
			m_pendingAction = LauncherAction::None;
			return action;
		}

		void ResetMouseButtons()
		{
			m_state.mouse.buttons = 0;
			m_state.mouse.leftPressed = false;
			m_state.mouse.leftReleased = false;
			m_state.hoverControl = -1;
			m_state.pressedControl = -1;
			m_pendingAction = LauncherAction::None;
		}

	private:
		static LauncherAction ActionForControl(int control)
		{
			switch (control)
			{
			case 0: return LauncherAction::ConfigureStorage;
			case 1: return LauncherAction::LaunchNorthstar;
			case 2: return LauncherAction::RunDiagnostics;
			default: return LauncherAction::None;
			}
		}

		LauncherUiState m_state;
		LauncherAction m_pendingAction = LauncherAction::None;
	};
} // namespace northstar::uwp
