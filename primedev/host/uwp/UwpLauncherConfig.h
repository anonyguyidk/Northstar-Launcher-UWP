#pragma once

#include "core/auth_token_policy.h"
#include "core/depot_acquisition_policy.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace northstar::uwp
{
	struct SteamCredentials
	{
		std::string authTicket;
		std::string depotKey;
		std::string accountName; // Steam account name for CM logon
	};

	enum class SteamReadiness
	{
		Missing,
		Invalid,
		Ready,
	};

	inline SteamReadiness ClassifySteamCredentials(SteamCredentials const& credentials)
	{
		if (credentials.authTicket.empty() && credentials.depotKey.empty())
			return SteamReadiness::Missing;
		constexpr std::size_t kMaxSteamFieldLength = 4096;
		if (credentials.authTicket.empty() || credentials.authTicket.size() > kMaxSteamFieldLength ||
			credentials.depotKey.size() > kMaxSteamFieldLength || credentials.accountName.empty() ||
			contains_unsafe_character(credentials.authTicket) ||
			contains_unsafe_character(credentials.depotKey))
			return SteamReadiness::Invalid;
		return SteamReadiness::Ready;
	}

	struct StorageSelection
	{
		std::string path;
		std::string accessToken;
		std::string source;
	};

	inline std::string NormalizeWindowsPath(std::string_view value)
	{
		std::string result(value);
		std::replace(result.begin(), result.end(), '/', '\\');
		while (result.size() > 3 && result.back() == '\\')
			result.pop_back();
		return result;
	}

	inline bool IsWindowsDrivePath(std::string_view value)
	{
		return value.size() >= 3 && std::isalpha(static_cast<unsigned char>(value[0])) != 0 && value[1] == ':' &&
			   (value[2] == '\\' || value[2] == '/');
	}

	inline bool IsSafeStoragePath(std::string_view value)
	{
		if (!IsWindowsDrivePath(value) || value.size() > 2048)
			return false;
		for (const unsigned char ch : value)
		{
			if (ch <= 0x1f || ch == 0x7f)
				return false;
		}
		std::string normalised = NormalizeWindowsPath(value);
		std::size_t offset = 3;
		while (offset <= normalised.size())
		{
			const std::size_t end = normalised.find('\\', offset);
			const std::string_view component(normalised.data() + offset, (end == std::string::npos ? normalised.size() : end) - offset);
			if (component == "..")
				return false;
			if (end == std::string::npos)
				break;
			offset = end + 1;
		}
		return true;
	}

	inline bool WindowsPathEqualOrChild(std::string_view candidate, std::string_view root)
	{
		std::string lhs = NormalizeWindowsPath(candidate);
		std::string rhs = NormalizeWindowsPath(root);
		std::transform(lhs.begin(), lhs.end(), lhs.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
		std::transform(rhs.begin(), rhs.end(), rhs.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
		if (lhs == rhs)
			return true;
		if (rhs.size() == 3 && rhs.back() == '\\')
			return lhs.size() > rhs.size() && lhs.compare(0, rhs.size(), rhs) == 0;
		return lhs.size() > rhs.size() && lhs.compare(0, rhs.size(), rhs) == 0 && lhs[rhs.size()] == '\\';
	}

	inline bool IsExternalStorageSelection(std::string_view candidate, std::string_view localStatePath)
	{
		if (!IsSafeStoragePath(candidate))
			return false;
		if (WindowsPathEqualOrChild(candidate, localStatePath))
			return false;
		// Reject system drive (C:\) to prevent accidental system folder access
		std::string normalized = NormalizeWindowsPath(candidate);
		if (normalized.size() >= 3 && std::toupper(static_cast<unsigned char>(normalized[0])) == 'C' && normalized[1] == ':' && normalized[2] == '\\')
			return false;
		return true;
	}

	inline std::string DepotTargetFor(std::string_view selectedPath)
	{
		if (!IsSafeStoragePath(selectedPath))
			return {};
		std::string root = NormalizeWindowsPath(selectedPath);
		if (root.size() == 3 && root.back() == '\\')
			root.pop_back();
		return root + "\\Northstar\\Titanfall2";
	}

	inline std::string SerializeStorageSelection(StorageSelection const& selection)
	{
		return "version=1\npath=" + selection.path + "\naccess=" + selection.accessToken + "\nsource=" + selection.source + "\n";
	}

	inline std::optional<StorageSelection> ParseStorageSelection(std::string_view text)
	{
		if (text.empty() || text.size() > 16384)
			return std::nullopt;
		StorageSelection selection;
		bool versionOk = false;
		std::size_t offset = 0;
		while (offset < text.size())
		{
			const std::size_t end = text.find('\n', offset);
			const std::string_view line = text.substr(offset, end == std::string_view::npos ? text.size() - offset : end - offset);
			const std::size_t equals = line.find('=');
			if (equals != std::string_view::npos)
			{
				const auto key = line.substr(0, equals);
				const auto value = line.substr(equals + 1);
				if (key == "version")
					versionOk = value == "1";
				else if (key == "path")
					selection.path = value;
				else if (key == "access")
					selection.accessToken = value;
				else if (key == "source")
					selection.source = value;
			}
			if (end == std::string_view::npos)
				break;
			offset = end + 1;
		}
		if (!versionOk || !IsSafeStoragePath(selection.path))
			return std::nullopt;
		return selection;
	}

	inline constexpr std::string_view kDefaultDiagnosticsExternalPath = "D:\\DevelopmentFiles";

	enum class DiagnosticsDestinationKind
	{
		LocalState,
		External,
	};

	struct DiagnosticsSelection
	{
		DiagnosticsDestinationKind kind = DiagnosticsDestinationKind::LocalState;
		std::string path;
		std::string accessToken;
		std::string source;
	};

	struct DiagnosticsTargetResolution
	{
		bool requestedExternal = false;
		bool usingExternal = false;
		bool fellBack = false;
		std::string activePath;
	};

	// Writability is deliberately sampled by the platform caller. Selecting an
	// external folder is a preference, never a promise that AppContainer can use it.
	inline DiagnosticsTargetResolution ResolveDiagnosticsTarget(
		DiagnosticsSelection const& selection, std::string_view localStatePath, bool externalAvailable, bool externalWritable)
	{
		DiagnosticsTargetResolution result;
		result.requestedExternal = selection.kind == DiagnosticsDestinationKind::External;
		result.usingExternal = result.requestedExternal && IsSafeStoragePath(selection.path) && externalAvailable && externalWritable;
		result.fellBack = result.requestedExternal && !result.usingExternal;
		result.activePath = result.usingExternal ? NormalizeWindowsPath(selection.path) : std::string(localStatePath);
		return result;
	}

	inline std::string SerializeDiagnosticsSelection(DiagnosticsSelection const& selection)
	{
		return "version=1\ndestination=" + std::string(selection.kind == DiagnosticsDestinationKind::External ? "external" : "local") +
			   "\npath=" + selection.path + "\naccess=" + selection.accessToken + "\nsource=" + selection.source + "\n";
	}

	inline std::optional<DiagnosticsSelection> ParseDiagnosticsSelection(std::string_view text)
	{
		if (text.empty() || text.size() > 16384)
			return std::nullopt;
		DiagnosticsSelection selection;
		bool versionOk = false;
		bool destinationSeen = false;
		std::size_t offset = 0;
		while (offset < text.size())
		{
			const std::size_t end = text.find('\n', offset);
			const std::string_view line = text.substr(offset, end == std::string_view::npos ? text.size() - offset : end - offset);
			const std::size_t equals = line.find('=');
			if (equals != std::string_view::npos)
			{
				const auto key = line.substr(0, equals);
				const auto value = line.substr(equals + 1);
				if (key == "version")
					versionOk = value == "1";
				else if (key == "destination")
				{
					destinationSeen = true;
					if (value == "external")
						selection.kind = DiagnosticsDestinationKind::External;
					else if (value == "local")
						selection.kind = DiagnosticsDestinationKind::LocalState;
					else
						return std::nullopt;
				}
				else if (key == "path")
					selection.path = value;
				else if (key == "access")
					selection.accessToken = value;
				else if (key == "source")
					selection.source = value;
			}
			if (end == std::string_view::npos)
				break;
			offset = end + 1;
		}
		if (!versionOk || !destinationSeen)
			return std::nullopt;
		if (selection.kind == DiagnosticsDestinationKind::External && !IsSafeStoragePath(selection.path))
			return std::nullopt;
		if (selection.kind == DiagnosticsDestinationKind::LocalState)
			selection.path.clear();
		return selection;
	}

} // namespace northstar::uwp
