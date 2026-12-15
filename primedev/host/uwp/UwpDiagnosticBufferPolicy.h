#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <string>
#include <string_view>

namespace northstar::uwp
{
	// Defense in depth for free-form diagnostic messages. Secret-entry paths do
	// not log values at all; this additionally redacts common accidental forms.
	inline std::string RedactDiagnosticText(std::string_view text)
	{
		std::string clean;
		clean.reserve(text.size());
		for (const unsigned char ch : text)
			clean.push_back(ch >= 0x20 && ch < 0x7f ? static_cast<char>(ch) : ' ');

		const std::string_view keys[] = {"pin=", "token=", "ticket=", "remid=", "sid=", "bearer=", "depot_key="};
		for (const auto key : keys)
		{
			std::size_t offset = 0;
			while ((offset = clean.find(key, offset)) != std::string::npos)
			{
				const std::size_t value = offset + key.size();
				const std::size_t end = clean.find_first_of(" &;\t", value);
				clean.replace(offset, (end == std::string::npos ? clean.size() : end) - offset, std::string(key) + "[redacted]");
				offset += key.size() + 10;
			}
		}

		// EA bearer and Steam JWT inputs have distinctive prefixes. Never allow
		// either to survive in a breadcrumb, even without a key/value label.
		for (const std::string_view prefix : {std::string_view("QV0"), std::string_view("eyJ")})
		{
			std::size_t offset = 0;
			while ((offset = clean.find(prefix, offset)) != std::string::npos)
			{
				const std::size_t end = clean.find_first_of(" &;\t", offset);
				clean.replace(offset, (end == std::string::npos ? clean.size() : end) - offset, "[redacted]");
				offset += 10;
			}
		}
		return clean;
	}

	inline bool AppendFlushedBreadcrumb(std::filesystem::path const& path, std::string_view milestone) noexcept;

	inline constexpr std::string_view kEntryLogVersionPrefix = "# Northstar UWP entry log; package=";

	inline std::string EntryLogVersionHeader(std::string_view packageVersion)
	{
		return std::string(kEntryLogVersionPrefix) + std::string(packageVersion);
	}

	// Returns the package version recorded in the first line, or an empty string
	// for legacy logs that predate versioned entry logs.
	inline std::string EntryLogPackageVersion(std::string_view firstLine)
	{
		if (!firstLine.empty() && firstLine.back() == '\r')
			firstLine.remove_suffix(1);
		if (!firstLine.starts_with(kEntryLogVersionPrefix))
			return {};
		return std::string(firstLine.substr(kEntryLogVersionPrefix.size()));
	}

	inline std::string EntryLogFilenameComponent(std::string_view value)
	{
		std::string safe;
		safe.reserve(value.size());
		for (const unsigned char ch : value)
			safe.push_back((std::isalnum(ch) || ch == '.' || ch == '-' || ch == '_') ? static_cast<char>(ch) : '_');
		return safe.empty() ? "legacy" : safe;
	}

	// Prepares one entry log for the current package. A non-empty log from a
	// different package (including an unversioned legacy log) is moved into
	// old_logs before a fresh version header is created. Same-version restarts
	// continue appending to the existing file. Returns false on I/O failure;
	// callers treat that as non-fatal and never truncate the original log.
	inline bool PrepareVersionedEntryLog(
		std::filesystem::path const& path,
		std::string_view packageVersion,
		std::string_view utcTimestamp,
		std::string_view uniqueSuffix) noexcept
	{
		try
		{
			if (!path.parent_path().empty())
				std::filesystem::create_directories(path.parent_path());

			bool needsHeader = true;
			std::error_code error;
			const bool exists = std::filesystem::exists(path, error) && !error;
			if (exists && std::filesystem::file_size(path, error) > 0 && !error)
			{
				std::ifstream input(path, std::ios::binary);
				std::string firstLine;
				std::getline(input, firstLine);
				input.close();
				const std::string previousVersion = EntryLogPackageVersion(firstLine);
				if (previousVersion == packageVersion)
				{
					needsHeader = false;
				}
				else
				{
					const auto archiveDirectory = path.parent_path() / L"old_logs";
					std::filesystem::create_directories(archiveDirectory);
					const std::string archiveName =
						"NorthstarUwpHost-entry-" + EntryLogFilenameComponent(previousVersion) + "-" +
						EntryLogFilenameComponent(utcTimestamp) + "-" + EntryLogFilenameComponent(uniqueSuffix) + ".log";
					const auto archivePath = archiveDirectory / archiveName;
					std::filesystem::rename(path, archivePath, error);
					if (error)
					{
						error.clear();
						if (!std::filesystem::copy_file(path, archivePath, std::filesystem::copy_options::none, error) || error)
							return false;
						std::filesystem::remove(path, error);
						if (error)
							return false;
					}
				}
			}

			return !needsHeader || AppendFlushedBreadcrumb(path, EntryLogVersionHeader(packageVersion));
		}
		catch (...)
		{
			return false;
		}
	}

	inline bool AppendFlushedBreadcrumb(std::filesystem::path const& path, std::string_view milestone) noexcept
	{
		try
		{
			std::ofstream stream(path, std::ios::app);
			stream << RedactDiagnosticText(milestone) << '\n';
			stream.flush();
			const bool flushed = stream.good();
			stream.close();
			return flushed && !stream.fail();
		}
		catch (...)
		{
			return false;
		}
	}
} // namespace northstar::uwp
