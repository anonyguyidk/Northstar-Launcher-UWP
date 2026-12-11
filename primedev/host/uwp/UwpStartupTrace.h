#pragma once

#include <winrt/Windows.Storage.h>

#include <filesystem>
#include <fstream>
#include <string_view>

namespace northstar::uwp
{
	// Every milestone is independently persisted. Do not rely on process exit to
	// flush a cached stream: Xbox can terminate a failing app before destruction.
	inline void WriteStartupTrace(std::string_view milestone) noexcept
	{
		try
		{
			const auto localFolder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
			const std::filesystem::path tracePath =
				std::filesystem::path(std::wstring(localFolder.Path().c_str(), localFolder.Path().size())) /
				L"NorthstarUwpHost-entry.log";

			std::ofstream trace(tracePath, std::ios::app);
			trace << milestone << '\n';
			trace.flush();
			trace.close();
		}
		catch (...)
		{
			// Diagnostics must never prevent the host from starting.
		}
	}
} // namespace northstar::uwp
