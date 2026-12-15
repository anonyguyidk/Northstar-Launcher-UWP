#pragma once

#include <windows.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.ApplicationModel.h>

#include "UwpDiagnosticBufferPolicy.h"
#include "UwpLauncherConfig.h"

#include <cstdio>
#include <ctime>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

namespace northstar::uwp
{
	namespace detail
	{
		inline std::mutex g_diagnosticsMutex;
		inline DiagnosticsSelection g_diagnosticsSelection;
		inline DiagnosticsTargetResolution g_diagnosticsResolution;
		inline std::filesystem::path g_diagnosticsDirectory;
		inline std::filesystem::path g_localStateDirectory;
		inline std::string g_diagnosticsDetail = "DIAGNOSTICS: LOCALSTATE (DEFAULT)";
		inline std::mutex g_startupTraceMutex;
		inline std::filesystem::path g_initializedTracePath;

		inline std::filesystem::path LocalStateDirectory()
		{
			const auto localFolder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
			return std::filesystem::path(std::wstring(localFolder.Path().c_str(), localFolder.Path().size()));
		}

		inline bool ProbeDirectory(std::filesystem::path const& directory)
		{
			try
			{
				std::filesystem::create_directories(directory);
				const auto probe = directory / (L".northstar-write-probe-" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
				const bool writable = AppendFlushedBreadcrumb(probe, "diagnostics write probe");
				std::error_code ignored;
				std::filesystem::remove(probe, ignored);
				return writable;
			}
			catch (...)
			{
				return false;
			}
		}
	} // namespace detail

	// Applies the persisted preference and probes the real target before any DLL
	// initialization. External failure is non-fatal and always falls back.
	inline DiagnosticsTargetResolution
	ConfigureDiagnosticsDestination(DiagnosticsSelection const& selection, std::filesystem::path const& localStatePath) noexcept
	{
		try
		{
			bool externalAvailable = false;
			if (selection.kind == DiagnosticsDestinationKind::External && IsSafeStoragePath(selection.path))
			{
				std::error_code error;
				externalAvailable = std::filesystem::is_directory(selection.path, error) && !error;
			}
			const bool externalWritable = externalAvailable && detail::ProbeDirectory(selection.path);
			auto resolution = ResolveDiagnosticsTarget(selection, localStatePath.string(), externalAvailable, externalWritable);
			const std::filesystem::path activePath = resolution.usingExternal ? std::filesystem::path(selection.path) : localStatePath;
			if (!detail::ProbeDirectory(activePath))
			{
				resolution.usingExternal = false;
				resolution.fellBack = resolution.requestedExternal;
				resolution.activePath = localStatePath.string();
			}

			std::lock_guard lock(detail::g_diagnosticsMutex);
			detail::g_localStateDirectory = localStatePath;
			detail::g_diagnosticsSelection = selection;
			detail::g_diagnosticsResolution = resolution;
			detail::g_diagnosticsDirectory = resolution.usingExternal ? activePath : localStatePath;
			detail::g_diagnosticsDetail =
				resolution.usingExternal
					? "DIAGNOSTICS: EXTERNAL DESTINATION READY"
					: (resolution.fellBack ? "EXTERNAL DIAGNOSTICS UNAVAILABLE; USING LOCALSTATE" : "DIAGNOSTICS: LOCALSTATE (DEFAULT)");
			return resolution;
		}
		catch (...)
		{
			std::lock_guard lock(detail::g_diagnosticsMutex);
			detail::g_localStateDirectory = localStatePath;
			detail::g_diagnosticsResolution = {};
			detail::g_diagnosticsResolution.fellBack = selection.kind == DiagnosticsDestinationKind::External;
			detail::g_diagnosticsResolution.requestedExternal = selection.kind == DiagnosticsDestinationKind::External;
			detail::g_diagnosticsResolution.activePath = localStatePath.string();
			detail::g_diagnosticsDirectory = localStatePath;
			detail::g_diagnosticsDetail = "EXTERNAL DIAGNOSTICS FAILED; USING LOCALSTATE";
			return detail::g_diagnosticsResolution;
		}
	}

	inline DiagnosticsTargetResolution GetDiagnosticsTargetResolution()
	{
		std::lock_guard lock(detail::g_diagnosticsMutex);
		return detail::g_diagnosticsResolution;
	}

	inline DiagnosticsSelection GetDiagnosticsSelection()
	{
		std::lock_guard lock(detail::g_diagnosticsMutex);
		return detail::g_diagnosticsSelection;
	}

	inline std::string GetDiagnosticsStatusText()
	{
		std::lock_guard lock(detail::g_diagnosticsMutex);
		return detail::g_diagnosticsDetail;
	}

	inline std::filesystem::path GetDiagnosticsDirectory()
	{
		std::lock_guard lock(detail::g_diagnosticsMutex);
		if (!detail::g_diagnosticsDirectory.empty())
			return detail::g_diagnosticsDirectory;
		return detail::LocalStateDirectory();
	}

	inline std::filesystem::path GetStartupTracePath()
	{
		return GetDiagnosticsDirectory() / L"NorthstarUwpHost-entry.log";
	}

	inline std::string CurrentPackageVersion()
	{
		try
		{
			static const std::string version = []
			{
				const auto packageVersion = winrt::Windows::ApplicationModel::Package::Current().Id().Version();
				return std::to_string(packageVersion.Major) + "." + std::to_string(packageVersion.Minor) + "." +
					std::to_string(packageVersion.Build) + "." + std::to_string(packageVersion.Revision);
			}();
			return version;
		}
		catch (...)
		{
			return "unpackaged";
		}
	}

	// Runs once per diagnostics path per process. The log carries its own
	// package version, so upgrades are detected even after LocalState or the
	// external diagnostics folder is reused by a newer MSIX.
	inline void EnsureVersionedStartupTrace(std::filesystem::path const& path) noexcept
	{
		if (detail::g_initializedTracePath == path)
			return;

		const std::time_t now = std::time(nullptr);
		std::tm utc {};
		gmtime_s(&utc, &now);
		char timestamp[32] {};
		std::strftime(timestamp, sizeof(timestamp), "%Y%m%dT%H%M%SZ", &utc);
		if (PrepareVersionedEntryLog(path, CurrentPackageVersion(), timestamp, std::to_string(GetCurrentProcessId())))
			detail::g_initializedTracePath = path;
	}

	inline void FallbackDiagnosticsToLocalState() noexcept
	{
		try
		{
			std::lock_guard lock(detail::g_diagnosticsMutex);
			if (detail::g_localStateDirectory.empty())
				detail::g_localStateDirectory = detail::LocalStateDirectory();
			detail::g_diagnosticsDirectory = detail::g_localStateDirectory;
			detail::g_diagnosticsResolution.usingExternal = false;
			detail::g_diagnosticsResolution.fellBack = detail::g_diagnosticsResolution.requestedExternal;
			detail::g_diagnosticsResolution.activePath = detail::g_localStateDirectory.string();
			detail::g_diagnosticsDetail = "EXTERNAL DIAGNOSTICS WRITE FAILED; USING LOCALSTATE";
		}
		catch (...)
		{
		}
	}

	// Every milestone is independently persisted. Do not rely on process exit to
	// flush a cached stream: Xbox can terminate a failing app before destruction.
	inline void WriteStartupTrace(std::string_view milestone) noexcept
	{
		try
		{
			const std::time_t now = std::time(nullptr);
			std::tm utc {};
			gmtime_s(&utc, &now);
			char timestamp[32] {};
			std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
			const std::string line = std::string("[") + timestamp + "] " + std::string(milestone);
			std::lock_guard traceLock(detail::g_startupTraceMutex);
			auto tracePath = GetStartupTracePath();
			EnsureVersionedStartupTrace(tracePath);
			if (!AppendFlushedBreadcrumb(tracePath, line) && GetDiagnosticsTargetResolution().usingExternal)
			{
				FallbackDiagnosticsToLocalState();
				tracePath = GetStartupTracePath();
				EnsureVersionedStartupTrace(tracePath);
				AppendFlushedBreadcrumb(tracePath, line);
			}
		}
		catch (...)
		{
			// Diagnostics must never prevent the host from starting.
		}
	}

	// Best-effort early-crash diagnostics for paths where the full Northstar
	// crash handler has not been constructed yet. Returns EXCEPTION_EXECUTE_HANDLER
	// so it can be used directly in an __except filter expression.
	inline LONG WriteExceptionTrace(const char* location, EXCEPTION_POINTERS* exceptionInfo) noexcept
	{
		try
		{
			if (!exceptionInfo || !exceptionInfo->ExceptionRecord)
				return EXCEPTION_EXECUTE_HANDLER;

			const EXCEPTION_RECORD* record = exceptionInfo->ExceptionRecord;
			const ULONG_PTR exceptionAddress = reinterpret_cast<ULONG_PTR>(record->ExceptionAddress);
			ULONG_PTR faultAddress = 0;
			if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
				faultAddress = record->ExceptionInformation[1];

			HMODULE module = nullptr;
			wchar_t modulePath[MAX_PATH] = L"<unknown>";
			const wchar_t* moduleName = modulePath;
			ULONG_PTR moduleRva = 0;
			if (GetModuleHandleExW(
					GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(record->ExceptionAddress),
					&module))
			{
				moduleRva = exceptionAddress - reinterpret_cast<ULONG_PTR>(module);
				if (GetModuleFileNameW(module, modulePath, ARRAYSIZE(modulePath)))
				{
					if (const wchar_t* separator = wcsrchr(modulePath, L'\\'))
						moduleName = separator + 1;
				}
			}

			wchar_t line[1024];
			swprintf_s(
				line,
				L"SEH location=%hs code=0x%08lX exceptionAddress=0x%p faultAddress=0x%p module=%ws moduleBase=0x%p rva=0x%llX",
				location,
				record->ExceptionCode,
				record->ExceptionAddress,
				reinterpret_cast<void*>(faultAddress),
				moduleName,
				module,
				static_cast<unsigned long long>(moduleRva));

			std::wofstream trace(GetStartupTracePath(), std::ios::app);
			trace << line << L'\n';
			trace.flush();
			trace.close();
		}
		catch (...)
		{
			// Crash reporting must not recurse into another failure.
		}
		return EXCEPTION_EXECUTE_HANDLER;
	}

	inline LONG WINAPI ForwardUnhandledException(EXCEPTION_POINTERS* exceptionInfo) noexcept
	{
		WriteExceptionTrace("unhandled", exceptionInfo);
		// Preserve normal Windows Error Reporting/minidump behavior.
		return EXCEPTION_CONTINUE_SEARCH;
	}
} // namespace northstar::uwp
