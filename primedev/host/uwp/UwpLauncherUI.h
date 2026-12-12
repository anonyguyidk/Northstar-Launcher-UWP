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
		Overview = 0,
		Storage = 1,
		AuthLan = 2,
		Main = Overview,
	};

	enum class LauncherAction : uint32_t
	{
		None = 0,
		ShowOverview,
		ShowStorage,
		ShowAuthLan,
		ConfigureStorage,
		ConfigureEa,
		ConfigureSteam,
		LaunchNorthstar,
		RunDiagnostics,
		TogglePortal,
		ToggleDepotDownload,
		SelectStorage,
		BrowseStorage,
		RescanStorage,
		CloseStorage,
		SelectDiagnosticsLocal,
		SelectDiagnosticsDevelopment,
		BrowseDiagnostics,
	};

	inline constexpr uint32_t kLauncherTabCount = 3;
	inline constexpr uint32_t kLauncherControlCount = 5; // Overview readiness cards.
	inline constexpr uint32_t kLauncherBottomControlCount = 2;
	inline constexpr uint32_t kMaxStorageOptions = 5;
	inline constexpr float kLauncherBodyTop = 0.225f;
	inline constexpr float kLauncherBodyBottom = 0.805f;
	inline constexpr float kLauncherBodyBottomPadding = 0.12f;

	inline constexpr LauncherRegion kLauncherControls[kLauncherControlCount] = {
		{0.04f, 0.225f, 0.96f, 0.335f},
		{0.04f, 0.350f, 0.96f, 0.460f},
		{0.04f, 0.475f, 0.96f, 0.585f},
		{0.04f, 0.600f, 0.96f, 0.710f},
		{0.04f, 0.725f, 0.96f, 0.835f},
	};

	inline LauncherRegion LauncherTabRegion(uint32_t index)
	{
		const float left = 0.04f + static_cast<float>(index) * 0.31f;
		return {left, 0.118f, left + 0.29f, 0.176f};
	}

	inline LauncherRegion LaunchBarRegion(uint32_t index)
	{
		return index == 0 ? LauncherRegion {0.04f, 0.855f, 0.68f, 0.935f} : LauncherRegion {0.70f, 0.855f, 0.96f, 0.935f};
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

	inline int LauncherTabAt(float x, float y)
	{
		for (uint32_t index = 0; index < kLauncherTabCount; ++index)
		{
			const auto region = LauncherTabRegion(index);
			if (x >= region.left && x <= region.right && y >= region.top && y <= region.bottom)
				return static_cast<int>(index);
		}
		return -1;
	}

	inline int LaunchBarControlAt(float x, float y)
	{
		for (uint32_t index = 0; index < kLauncherBottomControlCount; ++index)
		{
			const auto region = LaunchBarRegion(index);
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
		LauncherView view = LauncherView::Overview;
		bool storageReady = false;
		bool northstarReady = false;
		bool hostOnly = false;
		bool eaReady = false;
		bool steamReady = false;
		bool depotReady = false;
		bool runtimeReady = false;
		bool memoryReady = false;
		bool preflightReady = false;
		bool diagnosticsExternal = false;
		bool diagnosticsFallback = false;
		bool controllerConnected = false;
		bool keyboardActive = false;
		bool editingSecret = false;
		bool portalActive = false;
		std::string portalUrl;
		std::string portalPin;
		std::string portalStatus = "PORTAL STOPPED";
		std::string runtimeDetail = "RUNTIME NOT CHECKED";
		std::string memoryDetail = "MEMORY GUARD NOT CHECKED";
		std::string preflightDetail = "GAME FOLDER NOT CHECKED";
		std::string diagnosticsPath = "LOCALSTATE";
		std::string diagnosticsDetail = "DIAGNOSTICS: LOCALSTATE (DEFAULT)";
		int focusedControl = 0;
		int hoverControl = -1;
		int pressedControl = -1;
		int hoverTab = -1;
		int pressedTab = -1;
		float scrollOffset = 0.0f;
		MouseFrameState mouse;
		std::string statusMessage = "CONFIGURE AUTH + STORAGE TO PREPARE NORTHSTAR.";
		std::string authDetail = "EA + STEAM CREDENTIALS NOT CONFIGURED";
		std::string storagePath = "NOT CONFIGURED";
		std::string depotTarget = "DEPOT TARGET NOT CONFIGURED";
		bool depotDownloadActive = false;
		bool depotDownloadPaused = false;
		bool depotDownloadComplete = false;
		uint64_t bytesDownloaded = 0;
		uint64_t totalBytes = 0;
		std::string depotDownloadActivity = "";
		std::vector<StorageOptionState> storageOptions;

		bool LaunchAvailable() const
		{
			return storageReady && northstarReady && eaReady && steamReady && depotReady && runtimeReady && memoryReady && preflightReady &&
				   !(depotDownloadActive && !depotDownloadPaused && !depotDownloadComplete);
		}
		uint32_t BodyControlCount() const
		{
			switch (view)
			{
			case LauncherView::Overview:
				return kLauncherControlCount;
			case LauncherView::Storage:
				return static_cast<uint32_t>(storageOptions.size()) + 6;
			case LauncherView::AuthLan:
				return 3;
			}
			return 0;
		}
		uint32_t ControlCount() const { return BodyControlCount() + kLauncherBottomControlCount; }
	};

	inline float LauncherBodyRowHeight(LauncherUiState const& state, uint32_t index)
	{
		if (state.view == LauncherView::Storage)
			return 0.105f;
		if (state.view == LauncherView::AuthLan)
			return index == 2 ? 0.29f : 0.145f;
		return 0.125f;
	}

	inline float LauncherContentHeight(LauncherUiState const& state)
	{
		if (state.view == LauncherView::Overview)
			return static_cast<float>(kLauncherControlCount) * 0.125f + kLauncherBodyBottomPadding;
		float height = kLauncherBodyBottomPadding;
		for (uint32_t index = 0; index < state.BodyControlCount(); ++index)
			height += LauncherBodyRowHeight(state, index);
		return height;
	}

	inline LauncherRegion LauncherControlRegion(LauncherUiState const& state, uint32_t index)
	{
		const uint32_t bodyCount = state.BodyControlCount();
		if (index >= bodyCount)
			return LaunchBarRegion(index - bodyCount);
		if (state.view == LauncherView::Overview)
		{
			auto region = kLauncherControls[index];
			region.top -= state.scrollOffset;
			region.bottom -= state.scrollOffset;
			return region;
		}
		float top = kLauncherBodyTop;
		for (uint32_t current = 0; current < index; ++current)
			top += LauncherBodyRowHeight(state, current);
		return {0.04f, top - state.scrollOffset, 0.96f, top + LauncherBodyRowHeight(state, index) - 0.015f - state.scrollOffset};
	}

	// Owns interaction, tab selection, and focus-scrolling only. Credentials never
	// enter this state; the app supplies readiness and redacted status text.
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
		void SetRuntimeStatus(
			bool runtimeReady,
			bool memoryReady,
			bool preflightReady,
			std::string runtimeDetail,
			std::string memoryDetail,
			std::string preflightDetail)
		{
			m_state.runtimeReady = runtimeReady;
			m_state.memoryReady = memoryReady;
			m_state.preflightReady = preflightReady;
			m_state.runtimeDetail = std::move(runtimeDetail);
			m_state.memoryDetail = std::move(memoryDetail);
			m_state.preflightDetail = std::move(preflightDetail);
		}
		void SetDiagnosticsStatus(bool external, bool fallback, std::string path, std::string detail)
		{
			m_state.diagnosticsExternal = external;
			m_state.diagnosticsFallback = fallback;
			m_state.diagnosticsPath = std::move(path);
			m_state.diagnosticsDetail = std::move(detail);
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
		void
		SetDepotDownloadStatus(bool active, bool paused, bool complete, uint64_t bytesDownloaded, uint64_t totalBytes, std::string activity)
		{
			m_state.depotDownloadActive = active;
			m_state.depotDownloadPaused = paused;
			m_state.depotDownloadComplete = complete;
			m_state.bytesDownloaded = bytesDownloaded;
			m_state.totalBytes = totalBytes;
			m_state.depotDownloadActivity = std::move(activity);
		}
		void SetPortal(bool active, std::string url, std::string pin, std::string status = {})
		{
			m_state.portalActive = active;
			m_state.portalUrl = std::move(url);
			m_state.portalPin = std::move(pin);
			m_state.portalStatus = status.empty() ? (active ? "LISTENING ON PORT 8471" : "PORTAL STOPPED") : std::move(status);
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
			m_state.focusedControl = std::min<int>(m_state.focusedControl, static_cast<int>(m_state.ControlCount()) - 1);
			m_state.scrollOffset = (std::min)(m_state.scrollOffset, MaxScroll());
			EnsureFocusedVisible();
		}

		void SetView(LauncherView view)
		{
			m_state.view = view;
			m_state.focusedControl = 0;
			m_state.hoverControl = -1;
			m_state.pressedControl = -1;
			m_state.hoverTab = -1;
			m_state.pressedTab = -1;
			m_state.scrollOffset = 0.0f;
			m_pendingAction = LauncherAction::None;
		}

		void SwitchTab(int delta)
		{
			if (m_state.editingSecret || delta == 0)
				return;
			const int current = static_cast<int>(m_state.view);
			const int next = (current + (delta < 0 ? -1 : 1) + static_cast<int>(kLauncherTabCount)) % static_cast<int>(kLauncherTabCount);
			SetView(static_cast<LauncherView>(next));
		}

		void Navigate(int delta)
		{
			if (delta == 0 || m_state.editingSecret)
				return;
			const int direction = delta < 0 ? -1 : 1;
			const int count = static_cast<int>(m_state.ControlCount());
			m_state.focusedControl = (m_state.focusedControl + direction + count) % count;
			m_state.pressedControl = -1;
			EnsureFocusedVisible();
		}

		void ScrollBy(float delta)
		{
			if (m_state.editingSecret)
				return;
			m_state.scrollOffset = std::clamp(m_state.scrollOffset + delta, 0.0f, MaxScroll());
		}

		float MaxScroll() const { return (std::max)(0.0f, ContentHeight() - (kLauncherBodyBottom - kLauncherBodyTop)); }

		LauncherRegion ControlRegion(uint32_t index) const { return LauncherControlRegion(m_state, index); }

		LauncherAction ConfirmFocused()
		{
			if (m_state.editingSecret)
				return LauncherAction::None;
			const uint32_t bodyCount = m_state.BodyControlCount();
			if (m_state.focusedControl >= static_cast<int>(bodyCount))
				return m_state.focusedControl == static_cast<int>(bodyCount) ? LauncherAction::LaunchNorthstar
																			 : LauncherAction::RunDiagnostics;

			switch (m_state.view)
			{
			case LauncherView::Overview:
				switch (m_state.focusedControl)
				{
				case 0:
				case 2:
					return LauncherAction::ShowStorage;
				case 1:
				case 4:
					return LauncherAction::ShowAuthLan;
				case 3:
					return LauncherAction::RunDiagnostics;
				default:
					return LauncherAction::None;
				}
			case LauncherView::Storage:
			{
				const int options = static_cast<int>(m_state.storageOptions.size());
				if (m_state.focusedControl < options)
					return LauncherAction::SelectStorage;
				switch (m_state.focusedControl - options)
				{
				case 0:
					return LauncherAction::BrowseStorage;
				case 1:
					return LauncherAction::RescanStorage;
				case 2:
					return LauncherAction::ToggleDepotDownload;
				case 3:
					return LauncherAction::SelectDiagnosticsLocal;
				case 4:
					return LauncherAction::SelectDiagnosticsDevelopment;
				default:
					return LauncherAction::BrowseDiagnostics;
				}
			}
			case LauncherView::AuthLan:
				switch (m_state.focusedControl)
				{
				case 0:
					return LauncherAction::ConfigureEa;
				case 1:
					return LauncherAction::ConfigureSteam;
				case 2:
					return LauncherAction::TogglePortal;
				default:
					return LauncherAction::None;
				}
			}
			return LauncherAction::None;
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
			m_state.hoverTab = m_state.editingSecret ? -1 : LauncherTabAt(frame.pointerX, frame.pointerY);
			m_state.hoverControl = m_state.editingSecret ? -1 : ControlAt(frame.pointerX, frame.pointerY);
			if (m_state.editingSecret)
				return;
			if (frame.leftPressed)
			{
				m_state.pressedTab = m_state.hoverTab;
				m_state.pressedControl = m_state.hoverControl;
				if (m_state.hoverControl >= 0)
				{
					m_state.focusedControl = m_state.hoverControl;
					EnsureFocusedVisible();
				}
			}
			if (frame.leftReleased)
			{
				if (m_state.pressedTab >= 0 && m_state.pressedTab == m_state.hoverTab)
				{
					switch (m_state.pressedTab)
					{
					case 0:
						m_pendingAction = LauncherAction::ShowOverview;
						break;
					case 1:
						m_pendingAction = LauncherAction::ShowStorage;
						break;
					case 2:
						m_pendingAction = LauncherAction::ShowAuthLan;
						break;
					default:
						break;
					}
				}
				else if (m_state.pressedControl >= 0 && m_state.pressedControl == m_state.hoverControl)
					m_pendingAction = ConfirmFocused();
				m_state.pressedTab = -1;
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
			m_state.hoverTab = -1;
			m_state.pressedTab = -1;
			m_pendingAction = LauncherAction::None;
		}

	private:
		float ContentHeight() const { return LauncherContentHeight(m_state); }

		void EnsureFocusedVisible()
		{
			if (m_state.focusedControl >= static_cast<int>(m_state.BodyControlCount()))
				return;
			const auto region = ControlRegion(m_state.focusedControl);
			if (region.top < kLauncherBodyTop)
				m_state.scrollOffset -= kLauncherBodyTop - region.top;
			if (region.bottom > kLauncherBodyBottom)
				m_state.scrollOffset += region.bottom - kLauncherBodyBottom;
			m_state.scrollOffset = std::clamp(m_state.scrollOffset, 0.0f, MaxScroll());
		}
		int ControlAt(float x, float y) const
		{
			const int bottom = LaunchBarControlAt(x, y);
			if (bottom >= 0)
				return static_cast<int>(m_state.BodyControlCount()) + bottom;
			if (y < kLauncherBodyTop || y > kLauncherBodyBottom)
				return -1;
			for (uint32_t index = 0; index < m_state.BodyControlCount(); ++index)
			{
				const auto region = ControlRegion(index);
				if (region.bottom < kLauncherBodyTop || region.top > kLauncherBodyBottom)
					continue;
				if (x >= region.left && x <= region.right && y >= (std::max)(region.top, kLauncherBodyTop) &&
					y <= (std::min)(region.bottom, kLauncherBodyBottom))
					return static_cast<int>(index);
			}
			return -1;
		}

		LauncherUiState m_state;
		LauncherAction m_pendingAction = LauncherAction::None;
	};
} // namespace northstar::uwp
