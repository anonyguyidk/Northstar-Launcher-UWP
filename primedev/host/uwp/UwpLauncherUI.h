#pragma once

#include "UwpInput.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace northstar::uwp
{
	struct LauncherRegion
	{
		float left;
		float top;
		float right;
		float bottom;
	};

	enum class LauncherView
	{
		Main,
		Storage,
	};

	enum class LauncherAction : uint32_t
	{
		None = 0,
		ConfigureStorage,
		ConfigureEa,
		ConfigureSteam,
		LaunchNorthstar,
		RunDiagnostics,
		SelectStorage,
		BrowseStorage,
		RescanStorage,
		CloseStorage,
	};

	inline constexpr uint32_t kLauncherControlCount = 5;
	inline constexpr uint32_t kMaxStorageOptions = 5;
	inline constexpr LauncherRegion kLauncherControls[kLauncherControlCount] = {
		{0.55f, 0.25f, 0.95f, 0.33f},
		{0.55f, 0.37f, 0.95f, 0.45f},
		{0.55f, 0.49f, 0.95f, 0.57f},
		{0.55f, 0.61f, 0.95f, 0.69f},
		{0.55f, 0.73f, 0.95f, 0.81f},
	};

	inline LauncherRegion StorageControlRegion(uint32_t index)
	{
		const float top = 0.20f + static_cast<float>(index) * 0.074f;
		return {0.30f, top, 0.95f, top + 0.058f};
	}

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

	struct StorageOptionState
	{
		std::string path;
		uint64_t availableBytes = 0;
		bool spaceEnough = false;
	};

	struct LauncherUiState
	{
		LauncherView view = LauncherView::Main;
		bool storageReady = false;
		bool northstarReady = false;
		bool hostOnly = false;
		bool eaReady = false;
		bool steamReady = false;
		bool depotReady = false;
		bool controllerConnected = false;
		bool keyboardActive = false;
		bool editingSecret = false;
		int focusedControl = 0;
		int hoverControl = -1;
		int pressedControl = -1;
		MouseFrameState mouse;
		std::string statusMessage = "CONFIGURE AUTH + STORAGE TO PREPARE NORTHSTAR.";
		std::string authDetail = "EA + STEAM CREDENTIALS NOT CONFIGURED";
		std::string storagePath = "NOT CONFIGURED";
		std::string depotTarget = "DEPOT TARGET NOT CONFIGURED";
		std::vector<StorageOptionState> storageOptions;

		bool LaunchAvailable() const { return storageReady && northstarReady && eaReady && steamReady && depotReady; }
		uint32_t ControlCount() const
		{
			return view == LauncherView::Main ? kLauncherControlCount : static_cast<uint32_t>(storageOptions.size()) + 3;
		}
	};

	// Owns launcher interaction only. Credentials never enter this state; the app
	// supplies readiness booleans and non-secret path/status text for rendering.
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

		void SetReadiness(bool eaReady, bool steamReady, bool depotReady)
		{
			m_state.eaReady = eaReady;
			m_state.steamReady = steamReady;
			m_state.depotReady = depotReady;
		}

		void SetInputStatus(bool controllerConnected, bool keyboardActive)
		{
			m_state.controllerConnected = controllerConnected;
			m_state.keyboardActive = keyboardActive;
		}

		void SetStatus(std::string message) { m_state.statusMessage = std::move(message); }
		void SetAuthDetail(std::string message) { m_state.authDetail = std::move(message); }
		void SetStorageDetail(std::string path, std::string target)
		{
			m_state.storagePath = std::move(path);
			m_state.depotTarget = std::move(target);
		}
		void SetEditing(bool editing, std::string detail)
		{
			m_state.editingSecret = editing;
			m_state.authDetail = std::move(detail);
		}

		void SetStorageOptions(std::vector<StorageOptionState> options)
		{
			if (options.size() > kMaxStorageOptions)
				options.resize(kMaxStorageOptions);
			m_state.storageOptions = std::move(options);
			if (m_state.focusedControl >= static_cast<int>(m_state.ControlCount()))
				m_state.focusedControl = 0;
		}

		void SetView(LauncherView view)
		{
			m_state.view = view;
			m_state.focusedControl = 0;
			m_state.hoverControl = -1;
			m_state.pressedControl = -1;
			m_pendingAction = LauncherAction::None;
		}

		void Navigate(int delta)
		{
			if (delta == 0 || m_state.editingSecret)
				return;
			const int direction = delta < 0 ? -1 : 1;
			const int count = static_cast<int>(m_state.ControlCount());
			m_state.focusedControl = (m_state.focusedControl + direction + count) % count;
			m_state.pressedControl = -1;
		}

		LauncherAction ConfirmFocused()
		{
			if (m_state.editingSecret)
				return LauncherAction::None;
			if (m_state.view == LauncherView::Storage)
			{
				const int options = static_cast<int>(m_state.storageOptions.size());
				if (m_state.focusedControl < options)
					return LauncherAction::SelectStorage;
				if (m_state.focusedControl == options)
					return LauncherAction::BrowseStorage;
				if (m_state.focusedControl == options + 1)
					return LauncherAction::RescanStorage;
				return LauncherAction::CloseStorage;
			}
			switch (m_state.focusedControl)
			{
			case 0:
				return LauncherAction::ConfigureStorage;
			case 1:
				return LauncherAction::ConfigureEa;
			case 2:
				return LauncherAction::ConfigureSteam;
			case 3:
				return LauncherAction::LaunchNorthstar;
			case 4:
				return LauncherAction::RunDiagnostics;
			default:
				return LauncherAction::None;
			}
		}

		int FocusedStorageOption() const
		{
			return m_state.view == LauncherView::Storage && m_state.focusedControl >= 0 &&
						   m_state.focusedControl < static_cast<int>(m_state.storageOptions.size())
					   ? m_state.focusedControl
					   : -1;
		}

		void ApplyMouse(MouseFrameState const& frame)
		{
			m_state.mouse = frame;
			m_state.hoverControl = m_state.editingSecret ? -1 : ControlAt(frame.pointerX, frame.pointerY);
			if (m_state.editingSecret)
				return;
			if (frame.leftPressed)
			{
				m_state.pressedControl = m_state.hoverControl;
				if (m_state.hoverControl >= 0)
					m_state.focusedControl = m_state.hoverControl;
			}
			if (frame.leftReleased && m_state.pressedControl >= 0)
			{
				if (m_state.pressedControl == m_state.hoverControl)
					m_pendingAction = ConfirmFocused();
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
		int ControlAt(float x, float y) const
		{
			const uint32_t count = m_state.ControlCount();
			for (uint32_t index = 0; index < count; ++index)
			{
				const LauncherRegion region = m_state.view == LauncherView::Main ? kLauncherControls[index] : StorageControlRegion(index);
				if (x >= region.left && x <= region.right && y >= region.top && y <= region.bottom)
					return static_cast<int>(index);
			}
			return -1;
		}

		LauncherUiState m_state;
		LauncherAction m_pendingAction = LauncherAction::None;
	};
} // namespace northstar::uwp
