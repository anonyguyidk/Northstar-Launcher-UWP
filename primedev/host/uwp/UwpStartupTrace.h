#pragma once

#include <windows.h>
#include <winrt/Windows.Storage.h>

#include <cstdio>
#include <ctime>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace northstar::uwp
{
	inline std::filesystem::path GetStartupTracePath()
	{
		const auto localFolder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
		return std::filesystem::path(std::wstring(localFolder.Path().c_str(), localFolder.Path().size())) / L"NorthstarUwpHost-entry.log";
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

			std::ofstream trace(GetStartupTracePath(), std::ios::app);
			trace << '[' << timestamp << "] " << milestone << '\n';
			trace.flush();
			trace.close();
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
				L"SEH location=%hs code=0x%08lX exceptionAddress=0x%p faultAddress=0x%p module=%ws moduleBase=0x%p rva=0x%llX\n",
				location,
				record->ExceptionCode,
				record->ExceptionAddress,
				reinterpret_cast<void*>(faultAddress),
				moduleName,
				module,
				static_cast<unsigned long long>(moduleRva));

			std::wofstream trace(GetStartupTracePath(), std::ios::app);
			trace << line;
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
