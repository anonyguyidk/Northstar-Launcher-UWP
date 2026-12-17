// Northstar UWP Host Application
// Packaged launcher shell. UI and platform services stay outside NorthstarDLL.

#include <windows.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Input.h>
#include <winrt/Windows.Devices.Input.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <winrt/Windows.Storage.AccessCache.h>
#include <winrt/Windows.UI.ViewManagement.Core.h>

#include <future>

#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

#include "UwpStartupTrace.h"
#include "UwpFramePresenter.h"
#include "UwpCredentialStore.h"
#include "UwpCredentialStoreDpapi.h"
#include "UwpStorageScanner.h"
#include "UwpLanTokenPortal.h"
#include "LogUploader.h"
#include "UwpRuntimePolicy.h"
#include "core/memoryguard.h"
#include "core/uwp_auth_loader.h"
#include "core/uwp_depot_downloader.h"

#include <Xinput.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

using winrt::hstring;
using winrt::Windows::ApplicationModel::Core::CoreApplication;
using winrt::Windows::ApplicationModel::Core::CoreApplicationView;
using winrt::Windows::ApplicationModel::Core::IFrameworkView;
using winrt::Windows::ApplicationModel::Core::IFrameworkViewSource;
using winrt::Windows::Devices::Input::MouseDevice;
using winrt::Windows::Devices::Input::MouseEventArgs;
using winrt::Windows::Graphics::Display::DisplayInformation;
using winrt::Windows::System::VirtualKey;
using winrt::Windows::UI::Core::BackRequestedEventArgs;
using winrt::Windows::UI::Core::CharacterReceivedEventArgs;
using winrt::Windows::UI::Core::CoreDispatcher;
using winrt::Windows::UI::Core::CorePhysicalKeyStatus;
using winrt::Windows::UI::Core::CoreProcessEventsOption;
using winrt::Windows::UI::Core::CoreWindow;
using winrt::Windows::UI::Core::CoreWindowActivationState;
using winrt::Windows::UI::Core::CoreWindowEventArgs;
using winrt::Windows::UI::Core::KeyEventArgs;
using winrt::Windows::UI::Core::PointerEventArgs;
using winrt::Windows::UI::Core::SystemNavigationManager;
using winrt::Windows::UI::Core::VisibilityChangedEventArgs;
using winrt::Windows::UI::Core::WindowActivatedEventArgs;
using winrt::Windows::UI::Input::PointerUpdateKind;

// LAN Token Portal lifecycle functions (defined in UwpLanTokenPortal.cpp)

namespace
{
	using InitialiseFn = bool (*)();
	using ClearDeviceFn = void (*)();
	using SetGameRootFn = bool (*)(const wchar_t*);

	HMODULE s_northstarModule = nullptr;
	InitialiseFn s_initialise = nullptr;
	ClearDeviceFn s_clearDevice = nullptr;
	ClearDeviceFn s_clearContext = nullptr;
	SetGameRootFn s_setGameRoot = nullptr;
	unsigned int s_launchSequence = 0;
	std::optional<uint64_t> s_previousLaunchTotalMs;

	std::string HResultText(HRESULT value)
	{
		char text[16] {};
		std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(value));
		return text;
	}

	HMODULE LoadNorthstarModule()
	{
		__try
		{
			return LoadPackagedLibrary(L"NorthstarDLL.dll", 0);
		}
		__except (northstar::uwp::WriteExceptionTrace("LoadPackagedLibrary/DllMain", GetExceptionInformation()))
		{
			return nullptr;
		}
	}

	bool InitialiseNorthstarModule()
	{
		__try
		{
			return s_initialise();
		}
		__except (northstar::uwp::WriteExceptionTrace("NorthstarUwpHostInitialise", GetExceptionInformation()))
		{
			return false;
		}
	}

	bool LoadNorthstar()
	{
		northstar::uwp::WriteStartupTrace("DLL: before LoadPackagedLibrary(NorthstarDLL.dll)");
		northstar::uwp::RecordDiagnosticBreadcrumb("dll-load", "before LoadPackagedLibrary");
		s_northstarModule = LoadNorthstarModule();
		if (!s_northstarModule)
		{
			northstar::uwp::WriteStartupTrace(
				"DLL: LoadPackagedLibrary(NorthstarDLL.dll) returned null, error=" + std::to_string(GetLastError()));
			northstar::uwp::RecordDiagnosticBreadcrumb("error", "LoadPackagedLibrary returned null");
			return false;
		}
		northstar::uwp::WriteStartupTrace("DLL: LoadPackagedLibrary(NorthstarDLL.dll) returned successfully");
		northstar::uwp::RecordDiagnosticBreadcrumb("dll-load", "LoadPackagedLibrary succeeded");

		s_initialise = reinterpret_cast<InitialiseFn>(GetProcAddress(s_northstarModule, "NorthstarUwpHostInitialise"));
		s_clearDevice = reinterpret_cast<ClearDeviceFn>(GetProcAddress(s_northstarModule, "NorthstarUwpHostClearD3D11Device"));
		s_clearContext = reinterpret_cast<ClearDeviceFn>(GetProcAddress(s_northstarModule, "NorthstarUwpHostClearD3D11DeviceContext"));
		s_setGameRoot = reinterpret_cast<SetGameRootFn>(GetProcAddress(s_northstarModule, "NorthstarUwpHostSetGameRoot"));
		if (!s_initialise || !s_clearDevice || !s_clearContext || !s_setGameRoot)
		{
			northstar::uwp::WriteStartupTrace("DLL: required Northstar host export missing, error=" + std::to_string(GetLastError()));
			return false;
		}
		char offsets[320];
		std::snprintf(
			offsets,
			sizeof(offsets),
			"DLL: export RVAs initialise=0x%zX clearDevice=0x%zX clearContext=0x%zX setGameRoot=0x%zX",
			reinterpret_cast<uintptr_t>(s_initialise) - reinterpret_cast<uintptr_t>(s_northstarModule),
			reinterpret_cast<uintptr_t>(s_clearDevice) - reinterpret_cast<uintptr_t>(s_northstarModule),
			reinterpret_cast<uintptr_t>(s_clearContext) - reinterpret_cast<uintptr_t>(s_northstarModule),
			reinterpret_cast<uintptr_t>(s_setGameRoot) - reinterpret_cast<uintptr_t>(s_northstarModule));
		northstar::uwp::WriteStartupTrace(offsets);
		return true;
	}

	enum class CredentialStep
	{
		None,
		EaRemid,
		EaSid,
		EaBearer,
		SteamTicket,
		SteamDepotKey,
	};

	struct App : winrt::implements<App, IFrameworkViewSource, IFrameworkView>
	{
		IFrameworkView CreateView() { return *this; }
		void Initialize(CoreApplicationView const&) { northstar::uwp::WriteStartupTrace("CoreApplication: Initialize"); }
		void Load(hstring const&) { northstar::uwp::WriteStartupTrace("CoreApplication: Load"); }

		static int64_t NowUnix()
		{
			return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		}

		static bool IsDepotActiveState(NS::Depot::AcquisitionState state)
		{
			using NS::Depot::AcquisitionState;
			return state == AcquisitionState::ValidatingDiskSpace || state == AcquisitionState::FetchingManifest ||
				   state == AcquisitionState::Downloading || state == AcquisitionState::VerifyingIntegrity;
		}

		bool DepotDownloadActive() const { return m_depotDownloader && IsDepotActiveState(m_depotDownloader->GetProgress().state); }

		void SyncDepotDownloadStatus()
		{
			if (!m_depotDownloader)
			{
				m_ui.SetDepotDownloadStatus(false, false, false, 0, 0, "CONFIGURE STEAM AUTH + GAME FOLDER");
				return;
			}
			const auto progress = m_depotDownloader->GetProgress();
			if (progress.state != m_lastDepotTraceState || progress.currentError != m_lastDepotTraceError)
			{
				std::string trace = "Depot: state=" + std::string(NS::Depot::ToString(progress.state));
				if (!progress.currentError.empty())
					trace += " error=" + NS::Depot::RedactForLog(progress.currentError);
				northstar::uwp::WriteStartupTrace(trace);
				m_lastDepotTraceState = progress.state;
				m_lastDepotTraceError = progress.currentError;
			}
			const bool active = IsDepotActiveState(progress.state);
			const bool paused = progress.state == NS::Depot::AcquisitionState::Paused;
			const bool complete = progress.state == NS::Depot::AcquisitionState::Complete;
			std::string detail = NS::Depot::ToString(progress.state);
			if (progress.totalBytes > 0)
			{
				const uint64_t percent = (std::min)(100ull, progress.bytesDownloaded * 100ull / progress.totalBytes);
				detail += " // " + std::to_string(percent) + "%";
			}
			if (!progress.currentError.empty())
				detail += " // " + NS::Depot::RedactForLog(progress.currentError);
			m_ui.SetDepotDownloadStatus(active, paused, complete, progress.bytesDownloaded, progress.totalBytes, std::move(detail));
			if (complete && !m_depotCompletionHandled)
			{
				m_depotCompletionHandled = true;
				RefreshPreflight();
				m_ui.SetStatus("TITANFALL 2 DEPOT COMPLETE. GAME FOLDER PRE-FLIGHT REFRESHED.");
			}
		}

		void ToggleDepotDownload()
		{
			if (!m_storageReady || m_depotTarget.empty())
			{
				m_ui.SetStatus("DOWNLOAD LOCKED: SELECT A WRITABLE GAME FOLDER WITH 50 GB FREE.");
				return;
			}
			if (!m_steamReady)
			{
				m_ui.SetStatus("DOWNLOAD LOCKED: CONFIGURE STEAM AUTH FOR APPID 1237970.");
				return;
			}
			if (!m_depotDownloader || !m_depotReady)
			{
				m_ui.SetStatus("DOWNLOAD LOCKED: DEPOT BACKEND OR STORAGE IS NOT READY.");
				return;
			}

			const auto state = m_depotDownloader->GetProgress().state;
			std::optional<std::string> error;
			if (state == NS::Depot::AcquisitionState::Downloading)
			{
				error = m_depotDownloader->Pause();
				if (!error)
					m_ui.SetStatus("TITANFALL 2 DOWNLOAD PAUSED. RESUME MANIFEST SAVED.");
			}
			else if (IsDepotActiveState(state))
			{
				m_ui.SetStatus("DEPOT PREPARATION OR VERIFICATION IS ALREADY ACTIVE.");
				return;
			}
			else
			{
				if (state == NS::Depot::AcquisitionState::Complete || state == NS::Depot::AcquisitionState::Failed ||
					state == NS::Depot::AcquisitionState::Cancelled)
					RefreshAuthAndDepot();
				m_depotCompletionHandled = false;
				error = m_depotDownloader->Start();
				if (!error)
				{
					m_ui.SetStatus(
						state == NS::Depot::AcquisitionState::Paused ? "TITANFALL 2 DOWNLOAD RESUMED."
																	 : "TITANFALL 2 DOWNLOAD/UPDATE REQUESTED.");
					northstar::uwp::WriteStartupTrace("Depot: Start requested for app 1237970 depot 1237971");
				}
			}
			if (error)
			{
				m_ui.SetStatus("DEPOT DOWNLOAD ERROR: " + NS::Depot::RedactForLog(*error));
				northstar::uwp::WriteStartupTrace("Depot: Start/Pause failed: " + NS::Depot::RedactForLog(*error));
			}
			SyncDepotDownloadStatus();
		}

		void ApplyGameRoot()
		{
			SetNorthstarGameRoot(m_depotTarget);
			if (s_setGameRoot && !m_depotTarget.empty())
				s_setGameRoot(winrt::to_hstring(m_depotTarget).c_str());
		}

		void RefreshAuthAndDepot()
		{
			const auto parsed = northstar::uwp::parse_auth_config_fields(
				"https://northstar.tf", m_eaCredential.remid, m_eaCredential.sid, m_eaCredential.bearer_token, "offline");
			const auto classification =
				parsed.ok ? northstar::uwp::classify_credential(parsed.config.credential, NowUnix())
						  : northstar::uwp::AuthClassification {northstar::uwp::AuthState::Invalid, "credentials malformed"};
			m_eaReady = classification.state == northstar::uwp::AuthState::Valid;
			m_steamReady = northstar::uwp::ClassifySteamCredentials(m_steamCredentials) == northstar::uwp::SteamReadiness::Ready;

			if (!m_editingSecret)
			{
				if (m_eaReady && m_steamReady)
					m_ui.SetAuthDetail("EA + STEAM READY // VALUES [redacted]");
				else if (!classification.reason.empty() && !northstar::uwp::credential_is_blank(m_eaCredential))
					m_ui.SetAuthDetail("EA: " + classification.reason + " // VALUES [redacted]");
				else
					m_ui.SetAuthDetail("EA + STEAM CREDENTIALS NOT CONFIGURED");
			}

			if (m_depotDownloader)
			{
				const auto state = m_depotDownloader->GetProgress().state;
				if (IsDepotActiveState(state) || state == NS::Depot::AcquisitionState::Paused)
				{
					// Credential/portal refreshes must not destroy an active or
					// resumable acquisition session.
					m_depotReady = true;
					m_ui.SetReadiness(m_eaReady, m_steamReady, m_depotReady);
					return;
				}
			}
			m_depotReady = false;
			m_depotCompletionHandled = false;
			m_depotDownloader.reset();
			m_depotTarget = northstar::uwp::DepotTargetFor(m_storageSelection.path);
			if (m_storageReady && m_steamReady && !m_depotTarget.empty() &&
				NS::Depot::ValidateDiskSpace(northstar::uwp::AvailableStorageBytes(m_storageSelection.path)))
			{
				m_depotDownloader = NS::Depot::CreateUwpDepotDownloader(m_depotTarget, {}, {});
				m_depotDownloader->SetDiagnosticCallback([this](std::string_view message)
				{
					northstar::uwp::WriteStartupTrace("Depot: "+std::string(message));
				});
				if (m_depotDownloader)
				{
					const auto error = m_depotDownloader->Initialize(
						NS::Depot::kTitanfall2AppId,
						NS::Depot::kTitanfall2CoreDepotId,
						m_steamCredentials.authTicket,
						m_steamCredentials.depotKey,
						m_steamCredentials.accountName,
						{},
						{});
					m_depotReady = !error.has_value();
				}
			}
			m_ui.SetReadiness(m_eaReady, m_steamReady, m_depotReady);
			m_ui.SetStorageDetail(
				m_storageSelection.path.empty() ? "NOT CONFIGURED" : m_storageSelection.path,
				m_depotTarget.empty() ? "DEPOT TARGET NOT CONFIGURED" : m_depotTarget);
		}

		std::filesystem::path PackagedNorthstarPath() const
		{
			wchar_t path[MAX_PATH] {};
			const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
			return length > 0 ? std::filesystem::path(std::wstring(path, length)).parent_path() / L"NorthstarDLL.dll"
							  : std::filesystem::path {};
		}

		northstar::uwp::GameFolderPreflightInput BuildPreflightInput() const
		{
			northstar::uwp::GameFolderPreflightInput input;
			input.storagePath = m_storageSelection.path;
			input.depotTarget = m_depotTarget;
			input.packagedNorthstarPath = PackagedNorthstarPath().string();
			std::error_code error;
			input.storageExists = std::filesystem::exists(input.storagePath, error) && !error;
			error.clear();
			input.storageIsDirectory = std::filesystem::is_directory(input.storagePath, error) && !error;
			error.clear();
			input.depotExists = std::filesystem::exists(input.depotTarget, error) && !error;
			error.clear();
			input.depotIsDirectory = std::filesystem::is_directory(input.depotTarget, error) && !error;
			error.clear();
			input.packagedNorthstarExists = std::filesystem::exists(input.packagedNorthstarPath, error) && !error;
			error.clear();
			input.gameExecutableExists =
				std::filesystem::exists(std::filesystem::path(input.depotTarget) / "Titanfall2.exe", error) && !error;
			return input;
		}

		void RefreshPreflight()
		{
			m_loadPreflight = northstar::uwp::EvaluateLoadPreflight(BuildPreflightInput());
			if (!m_northstarReady)
				m_runtimeDetail = m_loadPreflight.detail;
			northstar::uwp::WriteStartupTrace("Preflight: " + m_loadPreflight.detail);
			northstar::uwp::RecordDiagnosticBreadcrumb("preflight", m_loadPreflight.detail);
		}

		void RefreshMemoryGuard()
		{
			const bool firstSample = m_memoryDetail == "MEMORY GUARD NOT CHECKED";
			const auto decision = NS::MemoryGuard::EvaluateCurrentGuard(0);
			m_memoryDecision = decision;
			char detail[192];
			std::snprintf(
				detail,
				sizeof(detail),
				"MEMORY %llu/%llu MB // 5 GB CEILING // %s",
				static_cast<unsigned long long>(decision.Usage / 1024 / 1024),
				static_cast<unsigned long long>(decision.EffectiveCeiling / 1024 / 1024),
				northstar::uwp::ShouldSafeAbortRuntime(decision) ? "SAFE ABORT" : "READY");
			m_memoryDetail = detail;
			if (firstSample || northstar::uwp::ShouldSafeAbortRuntime(decision))
				northstar::uwp::RecordDiagnosticBreadcrumb("memory-guard", detail);
		}

		void RefreshDiagnosticsStatus()
		{
			const auto resolution = northstar::uwp::GetDiagnosticsTargetResolution();
			m_ui.SetDiagnosticsStatus(
				resolution.usingExternal,
				resolution.fellBack,
				northstar::uwp::GetDiagnosticsDirectory().string(),
				northstar::uwp::GetDiagnosticsStatusText());
		}

		void ApplyDiagnosticsSelection(northstar::uwp::DiagnosticsSelection selection, bool persist)
		{
			m_diagnosticsSelection = std::move(selection);
			if (persist)
			{
				try
				{
					m_configStore.SaveDiagnosticsSelection(m_diagnosticsSelection);
				}
				catch (...)
				{
					m_ui.SetStatus("DIAGNOSTICS PREFERENCE COULD NOT BE SAVED; LOCALSTATE REMAINS AVAILABLE.");
					northstar::uwp::WriteStartupTrace("Diagnostics: preference persistence failed");
				}
			}
			northstar::uwp::ConfigureDiagnosticsDestination(m_diagnosticsSelection, m_localStatePath);
			RefreshDiagnosticsStatus();
			northstar::uwp::WriteStartupTrace("Diagnostics: " + northstar::uwp::GetDiagnosticsStatusText());
		}

		winrt::fire_and_forget PickDiagnosticsFolder()
		{
			const auto strong = get_strong();
			(void)strong;
			if (m_pickerActive)
				co_return;
			m_pickerActive = true;
			try
			{
				winrt::Windows::Storage::Pickers::FolderPicker picker;
				picker.SuggestedStartLocation(winrt::Windows::Storage::Pickers::PickerLocationId::ComputerFolder);
				picker.FileTypeFilter().Append(L"*");
				const auto folder = co_await picker.PickSingleFolderAsync();
				if (folder)
				{
					const auto token = winrt::Windows::Storage::AccessCache::StorageApplicationPermissions::FutureAccessList().Add(folder);
					ApplyDiagnosticsSelection(
						{northstar::uwp::DiagnosticsDestinationKind::External,
						 winrt::to_string(folder.Path()),
						 winrt::to_string(token),
						 "picker"},
						true);
					m_ui.SetStatus("DIAGNOSTICS DESTINATION SAVED. WRITABILITY PROBE COMPLETED.");
				}
			}
			catch (const winrt::hresult_error& error)
			{
				m_ui.SetStatus("DIAGNOSTICS FOLDER PICKER FAILED OR WAS CANCELLED.");
				northstar::uwp::WriteStartupTrace("Diagnostics: folder picker failed, hr=" + HResultText(error.code()));
			}
			m_pickerActive = false;
		}

		void SafeAbortRuntime(std::string reason)
		{
			if (!m_runtimeFault)
				northstar::uwp::WriteStartupTrace("Runtime: safe abort to launcher diagnostics; " + reason);
			northstar::uwp::RecordDiagnosticBreadcrumb("fatal", reason);
			m_runtimeFault = true;
			m_northstarReady = false;
			m_runtimeDetail = std::move(reason);
			northstar::uwp::StopLanTokenPortal();
			m_portalActive = false;
			m_ui.SetPortal(false, {}, {});
			if (s_clearContext)
				s_clearContext();
			if (s_clearDevice)
				s_clearDevice();
			m_ui.SetStatus("RUNTIME STOPPED SAFELY. LAUNCHER DIAGNOSTICS REMAIN AVAILABLE.");
		}

		void LoadLauncherConfiguration()
		{
			m_localStatePath = m_credentialStore.LocalStatePath();
			// One-time migration from PasswordVault to DPAPI LocalState
			m_credentialStore.MigrateFromPasswordVault();
			m_logUploadSettings = m_configStore.LoadLogUploadSettings();
			const auto diagnostics = m_configStore.LoadDiagnosticsSelection();
			ApplyDiagnosticsSelection(diagnostics.value_or(northstar::uwp::DiagnosticsSelection {}), false);
			NS::MemoryGuard::InitialiseMemoryGuard();
			RefreshMemoryGuard();
			m_eaCredential = m_credentialStore.LoadEaCredential();
			m_steamCredentials = m_credentialStore.LoadSteamCredentials();
			const auto stored = m_configStore.LoadStorageSelection();
			if (stored)
				m_storageSelection = *stored;

			std::error_code error;
			m_storageReady = !m_storageSelection.path.empty() &&
							 northstar::uwp::IsExternalStorageSelection(m_storageSelection.path, m_localStatePath) &&
							 std::filesystem::is_directory(m_storageSelection.path, error) && !error;
			m_depotTarget = m_storageReady ? northstar::uwp::DepotTargetFor(m_storageSelection.path) : std::string {};
			if (m_storageReady)
				ApplyGameRoot();
			RefreshAuthAndDepot();
			RefreshPreflight();
			northstar::uwp::WriteStartupTrace(
				std::string("Launcher: restored auth ea=") + (m_eaReady ? "ready" : "not-ready") +
				" steam=" + (m_steamReady ? "ready" : "not-ready") + " storage=" + (m_storageReady ? "ready" : "not-ready") +
				" depot=" + (m_depotReady ? "ready" : "not-ready"));
		}

		void ScanStorage()
		{
			std::vector<northstar::uwp::StorageOptionState> options;
			for (const auto& candidate : northstar::uwp::ScanStorageCandidates())
			{
				options.push_back({candidate.path, candidate.availableBytes, NS::Depot::ValidateDiskSpace(candidate.availableBytes)});
			}
			m_ui.SetStorageOptions(std::move(options));
			m_ui.SetStatus("FOUND " + std::to_string(m_ui.State().storageOptions.size()) + " STORAGE LOCATION(S). SELECT ONE OR BROWSE.");
			northstar::uwp::WriteStartupTrace("Storage: scan completed, candidates=" + std::to_string(m_ui.State().storageOptions.size()));
		}

		void OpenStorageBrowser()
		{
			m_ui.SetView(northstar::uwp::LauncherView::Storage);
			ScanStorage();
		}

		void SelectStoragePath(std::string path, std::string accessToken, std::string source)
		{
			if (DepotDownloadActive())
			{
				m_ui.SetStatus("PAUSE THE DEPOT DOWNLOAD BEFORE CHANGING THE GAME FOLDER.");
				return;
			}
			if (!northstar::uwp::IsExternalStorageSelection(path, m_localStatePath))
			{
				m_ui.SetStatus("STORAGE REJECTED: CHOOSE AN EXTERNAL DRIVE, NOT LOCALSTATE.");
				northstar::uwp::WriteStartupTrace("Storage: selection rejected by external-path policy");
				return;
			}
			std::error_code error;
			if (!std::filesystem::is_directory(path, error) || error)
			{
				m_ui.SetStatus("STORAGE UNAVAILABLE: RECONNECT THE DRIVE OR RESCAN.");
				northstar::uwp::WriteStartupTrace("Storage: selected directory is unavailable");
				return;
			}

			const std::string target = northstar::uwp::DepotTargetFor(path);
			std::filesystem::create_directories(target, error);
			if (error)
			{
				m_ui.SetStatus("STORAGE IS NOT WRITABLE. CHOOSE DEVELOPMENTFILES OR USB STORAGE.");
				northstar::uwp::WriteStartupTrace("Storage: external depot target could not be created");
				return;
			}

			m_storageSelection = {std::move(path), std::move(accessToken), std::move(source)};
			try
			{
				m_configStore.SaveStorageSelection(m_storageSelection);
			}
			catch (...)
			{
				m_ui.SetStatus("STORAGE SELECTED BUT GRANT COULD NOT BE SAVED.");
				northstar::uwp::WriteStartupTrace("Storage: selection persistence failed");
				return;
			}
			m_storageReady = true;
			m_depotTarget = northstar::uwp::DepotTargetFor(m_storageSelection.path);
			ApplyGameRoot();
			RefreshAuthAndDepot();
			RefreshPreflight();
			m_ui.SetView(northstar::uwp::LauncherView::Overview);
			m_ui.SetStatus("STORAGE SAVED. GAME FILES STAY IN PLACE; DEPOT USES EXTERNAL TARGET.");
			northstar::uwp::WriteStartupTrace(
				"Storage: external selection persisted, source=" + m_storageSelection.source + ", path=" + m_storageSelection.path);
		}

		winrt::fire_and_forget PickStorageFolder()
		{
			const auto strong = get_strong();
			(void)strong;
			if (m_pickerActive)
				co_return;
			m_pickerActive = true;
			try
			{
				winrt::Windows::Storage::Pickers::FolderPicker picker;
				picker.SuggestedStartLocation(winrt::Windows::Storage::Pickers::PickerLocationId::ComputerFolder);
				picker.FileTypeFilter().Append(L"*");
				const auto folder = co_await picker.PickSingleFolderAsync();
				if (folder)
				{
					const auto token = winrt::Windows::Storage::AccessCache::StorageApplicationPermissions::FutureAccessList().Add(folder);
					SelectStoragePath(winrt::to_string(folder.Path()), winrt::to_string(token), "picker");
				}
			}
			catch (const winrt::hresult_error& error)
			{
				m_ui.SetStatus("FOLDER PICKER FAILED OR WAS CANCELLED. DRIVE SCAN STILL AVAILABLE.");
				northstar::uwp::WriteStartupTrace("Storage: folder picker failed, hr=" + HResultText(error.code()));
			}
			m_pickerActive = false;
		}

		void ShowSystemKeyboard(bool show)
		{
			try
			{
				const auto input = winrt::Windows::UI::ViewManagement::Core::CoreInputView::GetForCurrentView();
				if (show)
					input.TryShow(winrt::Windows::UI::ViewManagement::Core::CoreInputViewKind::Keyboard);
				else
					input.TryHide();
			}
			catch (...)
			{
				northstar::uwp::WriteStartupTrace("Input: system keyboard visibility change unavailable");
			}
		}

		void UpdateCredentialPrompt()
		{
			std::string prompt;
			switch (m_credentialStep)
			{
			case CredentialStep::EaRemid:
				prompt = "ENTER EA REMID";
				break;
			case CredentialStep::EaSid:
				prompt = "ENTER EA SID";
				break;
			case CredentialStep::EaBearer:
				prompt = "ENTER EA BEARER TOKEN";
				break;
			case CredentialStep::SteamTicket:
				prompt = "ENTER STEAM AUTH TICKET";
				break;
			case CredentialStep::SteamDepotKey:
				prompt = "ENTER OPTIONAL DEPOT KEY";
				break;
			default:
				return;
			}
			m_ui.SetEditing(true, prompt + " // VALUE [redacted]");
			m_ui.SetStatus(prompt + ". ENTER: CONTINUE. ESC/B: CANCEL.");
		}

		void BeginCredentialEdit(bool steam)
		{
			m_editEaCredential = m_eaCredential;
			m_editSteamCredentials = m_steamCredentials;
			m_editBuffer.clear();
			m_credentialStep = steam ? CredentialStep::SteamTicket : CredentialStep::EaRemid;
			m_editingSecret = true;
			UpdateCredentialPrompt();
			ShowSystemKeyboard(true);
		}

		void FinishCredentialEdit(bool steam)
		{
			try
			{
				if (steam)
				{
					m_steamCredentials = m_editSteamCredentials;
					m_credentialStore.SaveSteamCredentials(m_steamCredentials);
					northstar::uwp::WriteStartupTrace("Auth: Steam credential persisted [redacted]");
				}
				else
				{
					m_eaCredential = m_editEaCredential;
					m_credentialStore.SaveEaCredential(m_eaCredential);
					northstar::uwp::WriteStartupTrace("Auth: EA credential persisted [redacted]");
				}
			}
			catch (...)
			{
				m_ui.SetStatus("CREDENTIAL SAVE FAILED. VALUES REMAIN MASKED; PLEASE RETRY.");
				northstar::uwp::WriteStartupTrace("Auth: credential persistence failed");
				return;
			}
			m_credentialStep = CredentialStep::None;
			m_editingSecret = false;
			m_editBuffer.clear();
			ShowSystemKeyboard(false);
			RefreshAuthAndDepot();
			m_ui.SetEditing(false, m_eaReady && m_steamReady ? "EA + STEAM READY // VALUES [redacted]" : "AUTH SAVED // VALUES [redacted]");
			m_ui.SetStatus("CREDENTIALS SAVED SECURELY. READINESS UPDATED; VALUES REMAIN MASKED.");
		}

		void CompleteCredentialStep()
		{
			switch (m_credentialStep)
			{
			case CredentialStep::EaRemid:
				if (m_editBuffer.empty())
				{
					m_ui.SetStatus("EA REMID IS REQUIRED.");
					return;
				}
				m_editEaCredential.remid = m_editBuffer;
				m_credentialStep = CredentialStep::EaSid;
				break;
			case CredentialStep::EaSid:
				if (m_editBuffer.empty())
				{
					m_ui.SetStatus("EA SID IS REQUIRED.");
					return;
				}
				m_editEaCredential.sid = m_editBuffer;
				m_credentialStep = CredentialStep::EaBearer;
				break;
			case CredentialStep::EaBearer:
				if (m_editBuffer.empty())
				{
					m_ui.SetStatus("EA BEARER TOKEN IS REQUIRED.");
					return;
				}
				m_editEaCredential.bearer_token = m_editBuffer;
				FinishCredentialEdit(false);
				return;
			case CredentialStep::SteamTicket:
				if (m_editBuffer.empty())
				{
					m_ui.SetStatus("STEAM AUTH TICKET IS REQUIRED.");
					return;
				}
				m_editSteamCredentials.authTicket = m_editBuffer;
				m_credentialStep = CredentialStep::SteamDepotKey;
				break;
			case CredentialStep::SteamDepotKey:
				m_editSteamCredentials.depotKey = m_editBuffer;
				FinishCredentialEdit(true);
				return;
			default:
				return;
			}
			m_editBuffer.clear();
			UpdateCredentialPrompt();
		}

		void CancelCredentialEdit()
		{
			if (!m_editingSecret)
				return;
			m_credentialStep = CredentialStep::None;
			m_editingSecret = false;
			m_editBuffer.clear();
			ShowSystemKeyboard(false);
			RefreshAuthAndDepot();
			m_ui.SetStatus("CREDENTIAL EDIT CANCELLED. SAVED VALUES UNCHANGED.");
		}

		void StartPortalServer()
		{
			northstar::uwp::StartLanTokenPortal(
				[this](const northstar::uwp::PortalSubmission& submission) -> bool
				{
					return HandlePortalSubmission(submission);
				},
				!m_logUploadSettings.bearerToken.empty(),
				m_logUploadSettings.webhookUrl);

			if (northstar::uwp::LanTokenPortalRunning())
			{
				m_portalActive = true;
				m_ui.SetPortal(true, northstar::uwp::LanTokenPortalUrl(), northstar::uwp::LanTokenPortalPin());
				m_ui.SetStatus("REMOTE PORTAL ACTIVE. OPEN URL ON PHONE/PC AND ENTER PIN.");
				northstar::uwp::WriteStartupTrace("Portal: started at " + northstar::uwp::LanTokenPortalUrl());
			}
			else
			{
				m_ui.SetStatus("PORTAL FAILED TO START. CHECK NETWORK CONNECTION.");
				northstar::uwp::WriteStartupTrace("Portal: failed to start");
			}
		}

		bool HandlePortalSubmission(const northstar::uwp::PortalSubmission& submission)
		{
			if (!m_dispatcher)
				return false;

			std::promise<bool> promise;
			auto future = promise.get_future();

			// Copy submission fields for async execution
			const std::string eaRemid = submission.eaRemid;
			const std::string eaSid = submission.eaSid;
			const std::string eaBearer = submission.eaBearer;
			const std::string steamTicket = submission.steamTicket;
			const std::string steamDepotKey = submission.steamDepotKey;
			const std::string steamUsername = submission.steamUsername;
			const bool clearLogsBearerToken = submission.clearLogsBearerToken;
			const std::string logsBearerToken = submission.logsBearerToken;
			const std::string webhookUrl = submission.webhookUrl;

			m_dispatcher.RunAsync(
				winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
				[this, eaRemid, eaSid, eaBearer, steamTicket, steamDepotKey, steamUsername,
				 clearLogsBearerToken, logsBearerToken, webhookUrl, &promise]()
				{
					try
					{
						northstar::uwp::Credential eaCred;
						eaCred.remid = eaRemid;
						eaCred.sid = eaSid;
						eaCred.bearer_token = eaBearer;
						m_credentialStore.SaveEaCredential(eaCred);

						northstar::uwp::SteamCredentials steamCred;
						steamCred.authTicket = steamTicket;
						steamCred.depotKey = steamDepotKey;
						steamCred.accountName = steamUsername;
						m_credentialStore.SaveSteamCredentials(steamCred);
						if (clearLogsBearerToken)
						{
							m_credentialStore.SaveLogsBearerToken({});
							m_logUploadSettings.bearerToken.clear();
						}
						else if (!logsBearerToken.empty())
						{
							m_credentialStore.SaveLogsBearerToken(logsBearerToken);
							m_logUploadSettings.bearerToken = logsBearerToken;
						}
						if (webhookUrl != m_logUploadSettings.webhookUrl)
						{
							if (!northstar::uwp::IsValidHttpsWebhookUrl(webhookUrl))
							{
								promise.set_value(false);
								return;
							}
							auto logSettings = m_logUploadSettings;
							logSettings.webhookUrl = webhookUrl;
							m_configStore.SaveLogUploadSettings(logSettings);
							m_logUploadSettings.webhookUrl = webhookUrl;
						}

						// Update in-memory copies
						m_eaCredential = eaCred;
						m_steamCredentials = steamCred;

						m_portalSaveCompleted.store(true);
						northstar::uwp::WriteStartupTrace("Portal: credentials and log settings saved via LAN [redacted]");
						northstar::uwp::StartBackgroundLogUpload(m_logUploadSettings);
						promise.set_value(true);
					}
					catch (...)
					{
						northstar::uwp::WriteStartupTrace("Portal: credential save failed");
						promise.set_value(false);
					}
				});

			return future.get();
		}

		void HandleAction(northstar::uwp::LauncherAction action)
		{
			using northstar::uwp::LauncherAction;
			switch (action)
			{
			case LauncherAction::ShowOverview:
				m_ui.SetView(northstar::uwp::LauncherView::Overview);
				break;
			case LauncherAction::ShowStorage:
				OpenStorageBrowser();
				break;
			case LauncherAction::ShowAuthLan:
				m_ui.SetView(northstar::uwp::LauncherView::AuthLan);
				break;
			case LauncherAction::SelectDiagnosticsLocal:
				ApplyDiagnosticsSelection({}, true);
				m_ui.SetStatus("DIAGNOSTICS SET TO LOCALSTATE.");
				break;
			case LauncherAction::SelectDiagnosticsDevelopment:
				ApplyDiagnosticsSelection(
					{northstar::uwp::DiagnosticsDestinationKind::External,
					 std::string(northstar::uwp::kDefaultDiagnosticsExternalPath),
					 {},
					 "development-files"},
					true);
				m_ui.SetStatus(northstar::uwp::GetDiagnosticsStatusText());
				break;
			case LauncherAction::BrowseDiagnostics:
				PickDiagnosticsFolder();
				break;
			case LauncherAction::ConfigureStorage:
				OpenStorageBrowser();
				break;
			case LauncherAction::ConfigureEa:
				BeginCredentialEdit(false);
				break;
			case LauncherAction::ConfigureSteam:
				BeginCredentialEdit(true);
				break;
			case LauncherAction::SelectStorage:
			{
				const int selected = m_ui.FocusedStorageOption();
				if (selected >= 0)
				{
					const auto& option = m_ui.State().storageOptions[selected];
					SelectStoragePath(option.path, {}, "scanner");
				}
				break;
			}
			case LauncherAction::BrowseStorage:
				PickStorageFolder();
				break;
			case LauncherAction::RescanStorage:
				ScanStorage();
				break;
			case LauncherAction::CloseStorage:
				m_ui.SetView(northstar::uwp::LauncherView::Overview);
				m_ui.SetStatus("STORAGE SELECTION CLOSED. SAVED SETTINGS UNCHANGED.");
				break;
			case LauncherAction::ToggleDepotDownload:
				ToggleDepotDownload();
				break;
			case LauncherAction::LaunchNorthstar:
				if (DepotDownloadActive())
				{
					m_ui.SetStatus("LAUNCH LOCKED: PAUSE OR COMPLETE THE TITANFALL 2 DOWNLOAD FIRST.");
					northstar::uwp::WriteStartupTrace("UI: launch blocked; depot acquisition active");
				}
				else if (!m_eaReady)
				{
					m_ui.SetStatus("LAUNCH LOCKED: CONFIGURE VALID EA AUTH FIRST.");
					northstar::uwp::WriteStartupTrace("UI: launch blocked; EA credential not ready");
				}
				else if (!m_steamReady)
				{
					m_ui.SetStatus("LAUNCH LOCKED: CONFIGURE STEAM AUTH FOR APPID 1237970.");
					northstar::uwp::WriteStartupTrace("UI: launch blocked; Steam credential not ready");
				}
				else if (!m_storageReady || !m_depotReady)
				{
					m_ui.SetStatus("LAUNCH LOCKED: SELECT STORAGE WITH 50 GB FREE.");
					northstar::uwp::WriteStartupTrace("UI: launch blocked; external depot target not ready");
				}
				else if (!m_northstarReady)
				{
					m_ui.SetStatus("LAUNCH LOCKED: NORTHSTARDLL.DLL IS NOT READY.");
					northstar::uwp::WriteStartupTrace("UI: launch blocked; NorthstarDLL.dll not ready");
				}
				else if (!northstar::uwp::EvaluateLaunchPreflight(BuildPreflightInput()).ready)
				{
					m_ui.SetStatus("LAUNCH LOCKED: TITANFALL2.EXE OR GAME FOLDER PRE-FLIGHT IS NOT READY.");
					northstar::uwp::WriteStartupTrace("UI: launch blocked; executable/game-folder preflight failed");
				}
				else if (northstar::uwp::ShouldSafeAbortRuntime(m_memoryDecision))
				{
					SafeAbortRuntime("MEMORY CEILING REACHED BEFORE LAUNCH");
				}
				else
				{
					m_ui.SetStatus("NORTHSTAR READY. AUTH, STORAGE, DEPOT, MEMORY, AND PRE-FLIGHT VALIDATED.");
					northstar::uwp::WriteStartupTrace("UI: gated launch readiness validated; download backend not started");
				}
				break;
			case LauncherAction::TogglePortal:
				if (m_portalActive)
				{
					northstar::uwp::StopLanTokenPortal();
					m_portalActive = false;
					m_ui.SetPortal(false, {}, {});
					m_ui.SetStatus("REMOTE TOKEN PORTAL STOPPED.");
					northstar::uwp::WriteStartupTrace("Portal: stopped by user");
				}
				else
				{
					StartPortalServer();
				}
				break;
			case LauncherAction::RunDiagnostics:
			{
				m_ui.SetStatus(
					"DIAGNOSTICS WRITTEN TO " + northstar::uwp::GetDiagnosticsDirectory().string() + ". SECRETS REMAIN REDACTED.");
				char text[384];
				std::snprintf(
					text,
					sizeof(text),
					"UI: diagnostic ea=%s steam=%s storage=%s depot=%s northstar=%s controller=%s keyboard=%s",
					m_eaReady ? "ready" : "not-ready",
					m_steamReady ? "ready" : "not-ready",
					m_storageReady ? "ready" : "not-ready",
					m_depotReady ? "ready" : "not-ready",
					m_northstarReady ? "ready" : "not-ready",
					m_controllerConnected ? "connected" : "disconnected",
					!m_keys.empty() ? "active" : "idle");
				northstar::uwp::WriteStartupTrace(text);
				northstar::uwp::RecordDiagnosticBreadcrumb("diagnostics", "manual summary requested");
				northstar::uwp::StartBackgroundLogUpload(m_logUploadSettings);
				break;
			}
			case LauncherAction::None:
			default:
				break;
			}
		}

		void ConsumeMouseFrame()
		{
			m_ui.ApplyMouse(m_mouseInput.ConsumeFrame());
			const auto action = m_ui.TakeAction();
			if (action != northstar::uwp::LauncherAction::None)
				HandleAction(action);
		}

		void SyncLauncherState()
		{
			const bool portalRunning = northstar::uwp::LanTokenPortalRunning();
			const bool portalSaved = m_portalSaveCompleted.exchange(false);
			if (portalSaved || (m_portalActive && !portalRunning))
				RefreshAuthAndDepot();
			m_portalActive = portalRunning;
			if (portalRunning)
				m_ui.SetPortal(true, northstar::uwp::LanTokenPortalUrl(), northstar::uwp::LanTokenPortalPin());
			else
				m_ui.SetPortal(false, {}, {}, portalSaved ? "SAVED + STOPPED" : "PORTAL STOPPED");
			m_ui.SetHostStatus(m_storageReady, m_northstarReady, !m_northstarReady);
			m_ui.SetReadiness(m_eaReady, m_steamReady, m_depotReady);
			m_ui.SetRuntimeStatus(
				m_northstarReady && !m_runtimeFault,
				!northstar::uwp::ShouldSafeAbortRuntime(m_memoryDecision),
				m_loadPreflight.ready,
				m_runtimeDetail,
				m_memoryDetail,
				m_loadPreflight.detail);
			RefreshDiagnosticsStatus();
			m_ui.SetInputStatus(m_controllerConnected, !m_keys.empty());
			m_ui.SetStorageDetail(
				m_storageSelection.path.empty() ? "NOT CONFIGURED" : m_storageSelection.path,
				m_depotTarget.empty() ? "DEPOT TARGET NOT CONFIGURED" : m_depotTarget);
			SyncDepotDownloadStatus();
		}

		void PollController()
		{
			XINPUT_STATE state {};
			const bool connected = XInputGetState(0, &state) == ERROR_SUCCESS;
			if (connected != m_controllerConnected)
			{
				m_controllerConnected = connected;
				northstar::uwp::WriteStartupTrace(std::string("Input: controller ") + (connected ? "connected" : "disconnected"));
			}
			if (!connected)
			{
				m_controllerDirection = 0;
				m_controllerA = false;
				return;
			}
			if (state.dwPacketNumber != m_controllerPacket)
			{
				m_controllerPacket = state.dwPacketNumber;
				if (m_controllerLogCount++ < 24)
				{
					char text[256];
					std::snprintf(
						text,
						sizeof(text),
						"Input: controller buttons=0x%04X lx=%.2f ly=%.2f rx=%.2f ry=%.2f lt=%.2f rt=%.2f",
						state.Gamepad.wButtons,
						state.Gamepad.sThumbLX / 32767.0,
						state.Gamepad.sThumbLY / 32767.0,
						state.Gamepad.sThumbRX / 32767.0,
						state.Gamepad.sThumbRY / 32767.0,
						state.Gamepad.bLeftTrigger / 255.0,
						state.Gamepad.bRightTrigger / 255.0);
					northstar::uwp::WriteStartupTrace(text);
				}
			}
			if (m_editingSecret || m_pickerActive)
				return;

			const auto& gamepad = state.Gamepad;
			const bool aDown = (gamepad.wButtons & XINPUT_GAMEPAD_A) != 0;
			if (aDown && !m_controllerA)
				HandleAction(m_ui.ConfirmFocused());
			m_controllerA = aDown;
			const bool up = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0 || gamepad.sThumbLY > 24576;
			const bool down = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0 || gamepad.sThumbLY < -24576;
			const bool left = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0 || gamepad.sThumbLX < -24576;
			const bool right = (gamepad.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0 || gamepad.sThumbLX > 24576;
			const int direction = up ? -1 : (down ? 1 : (left ? -1 : (right ? 1 : 0)));
			const bool horizontal = left || right;
			const bool shoulderTab = (gamepad.wButtons & (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER)) != 0;
			const ULONGLONG now = GetTickCount64();
			if (direction != m_controllerDirection || shoulderTab != m_controllerShoulder)
			{
				m_controllerDirection = direction;
				if (shoulderTab && !m_controllerShoulder)
					m_ui.SwitchTab((gamepad.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0 ? -1 : 1);
				else if (direction != 0)
				{
					if (horizontal)
						m_ui.SwitchTab(direction);
					else
						m_ui.Navigate(direction);
				}
				m_controllerShoulder = shoulderTab;
				m_controllerNextRepeat = now + 350;
			}
			else if (direction != 0 && now >= m_controllerNextRepeat)
			{
				if (horizontal)
					m_ui.SwitchTab(direction);
				else
					m_ui.Navigate(direction);
				m_controllerNextRepeat = now + 100;
			}
			// B/Back remains handled without shell suspension below.
		}

		void HandleMouseDelta(int deltaX, int deltaY)
		{
			const auto bounds = m_window.Bounds();
			m_mouseInput.RelativeDelta(deltaX, deltaY, bounds.Width, bounds.Height);
		}

		void HandlePointer(PointerEventArgs const& args, bool capture, bool release)
		{
			const auto point = args.CurrentPoint();
			const auto position = point.Position();
			const auto bounds = m_window.Bounds();
			m_mouseInput.AbsolutePosition(position.X, position.Y, bounds.Width, bounds.Height);
			const auto properties = point.Properties();
			m_mouseInput.SetButton(0x01, properties.IsLeftButtonPressed());
			m_mouseInput.SetButton(0x02, properties.IsRightButtonPressed());
			m_mouseInput.SetButton(0x04, properties.IsMiddleButtonPressed());
			m_mouseInput.SetButton(0x08, properties.IsXButton1Pressed());
			m_mouseInput.SetButton(0x10, properties.IsXButton2Pressed());
			switch (properties.PointerUpdateKind())
			{
			case PointerUpdateKind::LeftButtonPressed:
				m_mouseInput.SetButton(0x01, true);
				break;
			case PointerUpdateKind::LeftButtonReleased:
				m_mouseInput.SetButton(0x01, false);
				break;
			case PointerUpdateKind::RightButtonPressed:
				m_mouseInput.SetButton(0x02, true);
				break;
			case PointerUpdateKind::RightButtonReleased:
				m_mouseInput.SetButton(0x02, false);
				break;
			case PointerUpdateKind::MiddleButtonPressed:
				m_mouseInput.SetButton(0x04, true);
				break;
			case PointerUpdateKind::MiddleButtonReleased:
				m_mouseInput.SetButton(0x04, false);
				break;
			case PointerUpdateKind::XButton1Pressed:
				m_mouseInput.SetButton(0x08, true);
				break;
			case PointerUpdateKind::XButton1Released:
				m_mouseInput.SetButton(0x08, false);
				break;
			case PointerUpdateKind::XButton2Pressed:
				m_mouseInput.SetButton(0x10, true);
				break;
			case PointerUpdateKind::XButton2Released:
				m_mouseInput.SetButton(0x10, false);
				break;
			default:
				break;
			}
			if (capture)
				m_window.SetPointerCapture();
			else if (release && m_mouseInput.Buttons() == 0)
				m_window.ReleasePointerCapture();
		}

		void HandleKey(VirtualKey key, CorePhysicalKeyStatus const& status, bool down)
		{
			const int numericKey = static_cast<int>(key);
			if (down)
				m_keys.insert(numericKey);
			else
				m_keys.erase(numericKey);
			if (!m_editingSecret && m_keyboardLogCount++ < 40)
			{
				char text[160];
				std::snprintf(
					text,
					sizeof(text),
					"Input: key vk=%d down=%u scan=%u extended=%u repeat=%u",
					numericKey,
					down ? 1U : 0U,
					status.ScanCode,
					status.IsExtendedKey ? 1U : 0U,
					status.RepeatCount);
				northstar::uwp::WriteStartupTrace(text);
			}
		}

		void Run()
		{
			m_launchStartedMs = GetTickCount64();
			northstar::uwp::BeginDiagnosticSession(s_launchSequence++ == 0, s_previousLaunchTotalMs);
			northstar::uwp::WriteStartupTrace("CoreApplication: Run entered");
			northstar::uwp::RecordDiagnosticBreadcrumb("launch", "CoreApplication Run entered");
			CoreWindow window = CoreWindow::GetForCurrentThread();
			if (!window)
			{
				northstar::uwp::WriteStartupTrace("Window: CoreWindow unavailable; cannot create launcher UI");
				CoreApplication::Exit();
				return;
			}
			try
			{
				window.PointerCursor(nullptr);
				northstar::uwp::WriteStartupTrace("Input: CoreWindow system pointer cursor hidden");
			}
			catch (const winrt::hresult_error& error)
			{
				northstar::uwp::WriteStartupTrace("Input: hiding pointer cursor failed, hr=" + HResultText(error.code()));
			}
			northstar::uwp::WriteStartupTrace("Window: before CoreWindow Activate");
			window.Activate();
			northstar::uwp::WriteStartupTrace("Window: after CoreWindow Activate");
			LoadLauncherConfiguration();

#ifndef NORTHSTAR_UWP_HOST_ONLY
			if (!m_loadPreflight.ready)
			{
				m_runtimeFault = true;
				m_runtimeDetail = m_loadPreflight.detail + " // DLL LOAD SKIPPED";
				m_ui.SetStatus("RUNTIME PRE-FLIGHT BLOCKED DLL LOAD. LAUNCHER DIAGNOSTICS AVAILABLE.");
			}
			else if (northstar::uwp::ShouldSafeAbortRuntime(m_memoryDecision))
			{
				SafeAbortRuntime("MEMORY GUARD BLOCKED DLL LOAD");
			}
			else
			{
				northstar::uwp::WriteStartupTrace("Runtime: pre-flight and memory gates passed; flushing before DLL entry");
				northstar::uwp::RecordDiagnosticBreadcrumb("runtime", "pre-flight and memory gates passed");
				if (!LoadNorthstar())
				{
					m_runtimeFault = true;
					m_runtimeDetail = "NORTHSTARDLL.DLL LOAD OR EXPORT RESOLUTION FAILED";
					m_ui.SetStatus("DLL LOAD FAILED. LAUNCHER DIAGNOSTICS AVAILABLE.");
				}
				else
				{
					ApplyGameRoot();
					northstar::uwp::WriteStartupTrace("Runtime: immediately before NorthstarUwpHostInitialise entry");
					northstar::uwp::RecordDiagnosticBreadcrumb("runtime-init", "before NorthstarUwpHostInitialise");
					const bool started = InitialiseNorthstarModule();
					northstar::uwp::WriteStartupTrace(
						std::string("Northstar: host initialisation started=") + (started ? "true" : "false"));
					northstar::uwp::RecordDiagnosticBreadcrumb(
						started ? "runtime-init" : "error", started ? "host initialisation succeeded" : "host initialisation failed");
					if (!started)
					{
						m_runtimeFault = true;
						m_runtimeDetail = "NORTHSTAR INITIALISATION, MINHOOK, OR MEMORY GATE FAILED";
						m_ui.SetStatus("RUNTIME INIT FAILED SAFELY. LAUNCHER DIAGNOSTICS AVAILABLE.");
					}
					else
					{
						m_northstarReady = true;
						m_runtimeDetail = "NORTHSTAR RUNTIME READY";
					}
				}
			}
#else
			m_runtimeDetail = "HOST-ONLY BUILD // DLL LOAD SKIPPED";
			northstar::uwp::WriteStartupTrace("Host-only: NorthstarDLL loading skipped");
#endif
			northstar::uwp::WriteStartupTrace("Graphics: before D3D11 device and CoreWindow swapchain creation");
			HRESULT graphicsResult = m_presenter.Initialise(window);
			if (FAILED(graphicsResult))
			{
				northstar::uwp::WriteStartupTrace("Graphics: initialization failed, hr=" + HResultText(graphicsResult));
				CoreApplication::Exit();
				return;
			}
			northstar::uwp::WriteStartupTrace("Graphics: D3D11 launcher swapchain ready");
			SyncLauncherState();
			CoreDispatcher dispatcher = window.Dispatcher();
			m_dispatcher = dispatcher;
			bool firstFrame = true;
			ULONGLONG nextMemorySample = GetTickCount64() + 1000;
			while (!m_quit)
			{
				dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
				if (m_quit)
					break;
				PollController();
				ConsumeMouseFrame();
				const ULONGLONG now = GetTickCount64();
				if (now >= nextMemorySample)
				{
					RefreshMemoryGuard();
					if (m_northstarReady && northstar::uwp::ShouldSafeAbortRuntime(m_memoryDecision))
						SafeAbortRuntime("MEMORY CEILING OR PRESSURE SAFE-ABORT TRIGGERED");
					nextMemorySample = now + 1000;
				}
				SyncLauncherState();
				graphicsResult = m_presenter.Present(m_ui.State());
				if (FAILED(graphicsResult))
				{
					northstar::uwp::WriteStartupTrace("Graphics: Present failed, hr=" + HResultText(graphicsResult));
					CoreApplication::Exit();
					return;
				}
				if (firstFrame)
				{
					firstFrame = false;
					northstar::uwp::WriteStartupTrace("Graphics: first launcher frame presented");
					northstar::uwp::RecordDiagnosticBreadcrumb("first-frame", "launcher frame presented");
					northstar::uwp::CompleteDiagnosticSession();
					s_previousLaunchTotalMs = GetTickCount64() - m_launchStartedMs;
					northstar::uwp::StartBackgroundLogUpload(m_logUploadSettings);
				}
			}
			northstar::uwp::WriteStartupTrace("Window: frame presentation loop exited");
		}

		void Uninitialize()
		{
			if (m_depotDownloader && m_depotDownloader->GetProgress().state == NS::Depot::AcquisitionState::Downloading)
				m_depotDownloader->Pause();
			northstar::uwp::StopLanTokenPortal();
			m_portalActive = false;
			CancelCredentialEdit();
			if (s_clearContext)
				s_clearContext();
			if (s_clearDevice)
				s_clearDevice();
			northstar::uwp::WriteStartupTrace("Northstar: D3D cleanup completed");
		}
		void OnDisplayInformationChanged(DisplayInformation const&, IInspectable const&) {}

		void SetWindow(CoreWindow const& window)
		{
			northstar::uwp::WriteStartupTrace("Window: SetWindow");
			m_window = window;
			try
			{
				m_mouseDevice = MouseDevice::GetForCurrentView();
				if (m_mouseDevice)
				{
					m_mouseDevice.MouseMoved(
						[this](MouseDevice const&, MouseEventArgs const& args)
						{
							const auto delta = args.MouseDelta();
							HandleMouseDelta(delta.X, delta.Y);
						});
					northstar::uwp::WriteStartupTrace("Input: relative MouseDevice deltas preferred; absolute fallback enabled");
				}
			}
			catch (const winrt::hresult_error& error)
			{
				northstar::uwp::WriteStartupTrace("Input: MouseDevice initialization failed, hr=" + HResultText(error.code()));
			}
			SystemNavigationManager::GetForCurrentView().BackRequested(
				[this](IInspectable const&, BackRequestedEventArgs const& args)
				{
					args.Handled(true);
					if (m_editingSecret)
						CancelCredentialEdit();
					else if (m_ui.State().view != northstar::uwp::LauncherView::Overview)
						HandleAction(northstar::uwp::LauncherAction::ShowOverview);
					northstar::uwp::WriteStartupTrace("Input: B/Back handled by launcher; shell suspension prevented");
				});
			window.KeyDown(
				[this](CoreWindow const&, KeyEventArgs const& args)
				{
					HandleKey(args.VirtualKey(), args.KeyStatus(), true);
					if (m_editingSecret)
					{
						if (args.VirtualKey() == VirtualKey::Enter)
							CompleteCredentialStep();
						else if (args.VirtualKey() == VirtualKey::Escape)
							CancelCredentialEdit();
						else if (args.VirtualKey() == VirtualKey::Back && !m_editBuffer.empty())
							m_editBuffer.pop_back();
						return;
					}
					switch (args.VirtualKey())
					{
					case VirtualKey::Up:
						m_ui.Navigate(-1);
						break;
					case VirtualKey::Down:
						m_ui.Navigate(1);
						break;
					case VirtualKey::Left:
						m_ui.SwitchTab(-1);
						break;
					case VirtualKey::Right:
						m_ui.SwitchTab(1);
						break;
					case VirtualKey::PageUp:
						m_ui.ScrollBy(-0.20f);
						break;
					case VirtualKey::PageDown:
						m_ui.ScrollBy(0.20f);
						break;
					case VirtualKey::Enter:
						if (args.KeyStatus().RepeatCount == 1)
							HandleAction(m_ui.ConfirmFocused());
						break;
					case VirtualKey::Escape:
						if (m_ui.State().view != northstar::uwp::LauncherView::Overview)
							HandleAction(northstar::uwp::LauncherAction::ShowOverview);
						else
						{
							m_quit = true;
							CoreApplication::Exit();
						}
						break;
					default:
						break;
					}
				});
			window.KeyUp([this](CoreWindow const&, KeyEventArgs const& args) { HandleKey(args.VirtualKey(), args.KeyStatus(), false); });
			window.CharacterReceived(
				[this](CoreWindow const&, CharacterReceivedEventArgs const& args)
				{
					if (!m_editingSecret)
						return;
					const uint32_t code = args.KeyCode();
					if (code > 0x20 && code < 0x7f && m_editBuffer.size() < 4096)
						m_editBuffer.push_back(static_cast<char>(code));
					// Never log character codes or text while a secret field is active.
				});
			window.PointerMoved([this](CoreWindow const&, PointerEventArgs const& args) { HandlePointer(args, false, false); });
			window.PointerPressed([this](CoreWindow const&, PointerEventArgs const& args) { HandlePointer(args, true, false); });
			window.PointerReleased([this](CoreWindow const&, PointerEventArgs const& args) { HandlePointer(args, false, true); });
			window.PointerWheelChanged(
				[this](CoreWindow const&, PointerEventArgs const& args)
				{
					const int delta = args.CurrentPoint().Properties().MouseWheelDelta();
					if (delta != 0)
						m_ui.ScrollBy(delta > 0 ? -0.08f : 0.08f);
				});
			window.PointerCaptureLost(
				[this](CoreWindow const&, PointerEventArgs const&)
				{
					m_mouseInput.ResetButtons();
					m_ui.ResetMouseButtons();
				});
			window.Activated(
				[this](CoreWindow const&, WindowActivatedEventArgs const& args)
				{
					if (args.WindowActivationState() == CoreWindowActivationState::Deactivated)
					{
						m_keys.clear();
						m_mouseInput.ResetButtons();
						m_ui.ResetMouseButtons();
						m_controllerDirection = 0;
						m_controllerA = false;
					}
				});
			window.VisibilityChanged(
				[this](CoreWindow const&, VisibilityChangedEventArgs const& args)
				{
					if (!args.Visible())
					{
						if (m_depotDownloader)
						{
							auto state = m_depotDownloader->GetProgress().state;
							if (state == NS::Depot::AcquisitionState::Downloading ||
							    state == NS::Depot::AcquisitionState::FetchingManifest ||
							    state == NS::Depot::AcquisitionState::ValidatingDiskSpace ||
							    state == NS::Depot::AcquisitionState::VerifyingIntegrity)
							{
								m_depotDownloader->Pause();
							}
						}
						northstar::uwp::StopLanTokenPortal();
						m_portalActive = false;
						m_ui.SetPortal(false, {}, {});
						m_keys.clear();
						m_mouseInput.ResetButtons();
						m_ui.ResetMouseButtons();
						m_controllerDirection = 0;
						m_controllerA = false;
					}
				});
			window.Closed([this](CoreWindow const&, CoreWindowEventArgs const&) { m_quit = true; });
			northstar::uwp::WriteStartupTrace("Input: launcher controls ready; B/Back handled without suspension");
		}

		northstar::uwp::FramePresenter m_presenter;
		CoreWindow m_window {nullptr};
		CoreDispatcher m_dispatcher {nullptr};
		MouseDevice m_mouseDevice {nullptr};
		northstar::uwp::MouseInput m_mouseInput;
		northstar::uwp::LauncherUiModel m_ui;
		northstar::uwp::CredentialStore m_configStore;
		northstar::uwp::DpapiCredentialStore m_credentialStore;
		northstar::uwp::Credential m_eaCredential;
		northstar::uwp::Credential m_editEaCredential;
		northstar::uwp::SteamCredentials m_steamCredentials;
		northstar::uwp::SteamCredentials m_editSteamCredentials;
		northstar::uwp::StorageSelection m_storageSelection;
		std::unique_ptr<NS::Depot::IUwpDepotDownloader> m_depotDownloader;
		std::set<int> m_keys;
		std::string m_localStatePath;
		std::string m_depotTarget;
		std::string m_editBuffer;
		northstar::uwp::DiagnosticsSelection m_diagnosticsSelection;
		northstar::uwp::LogUploadSettings m_logUploadSettings;
		northstar::uwp::PreflightDecision m_loadPreflight;
		NS::MemoryGuard::GuardDecision m_memoryDecision;
		std::string m_runtimeDetail = "RUNTIME NOT CHECKED";
		std::string m_memoryDetail = "MEMORY GUARD NOT CHECKED";
		std::atomic<bool> m_portalSaveCompleted {false};
		bool m_runtimeFault = false;
		CredentialStep m_credentialStep = CredentialStep::None;
		bool m_controllerConnected = false;
		bool m_northstarReady = false;
		bool m_storageReady = false;
		bool m_eaReady = false;
		bool m_steamReady = false;
		bool m_depotReady = false;
		bool m_depotCompletionHandled = false;
		NS::Depot::AcquisitionState m_lastDepotTraceState = NS::Depot::AcquisitionState::Idle;
		std::string m_lastDepotTraceError;
		bool m_editingSecret = false;
		bool m_pickerActive = false;
		bool m_portalActive = false;
		uint32_t m_controllerPacket = 0;
		int m_controllerDirection = 0;
		bool m_controllerA = false;
		bool m_controllerShoulder = false;
		ULONGLONG m_controllerNextRepeat = 0;
		ULONGLONG m_launchStartedMs = 0;
		int m_controllerLogCount = 0;
		int m_keyboardLogCount = 0;
		bool m_quit = false;
	};
} // namespace

int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	winrt::init_apartment();
	SetUnhandledExceptionFilter(northstar::uwp::ForwardUnhandledException);
	northstar::uwp::WriteStartupTrace("wWinMain: entered");
	CoreApplication::Run(App());
	northstar::uwp::WriteStartupTrace("CoreApplication: after Run");
	winrt::uninit_apartment();
	return 0;
}

#else
int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	return 0;
}
#endif
