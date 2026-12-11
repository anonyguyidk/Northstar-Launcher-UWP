#include "config/profile.h"
#include "dedicated/dedicated.h"

#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
#include <winrt/Windows.Storage.h>
// The UWP/GDK host target must link the Windows Runtime app data API set
// (windowsapp.lib / the C++/WinRT runtime) for ApplicationData::Current().
#endif

std::string NORTHSTAR_FOLDER_PREFIX;

namespace
{
	std::filesystem::path g_NorthstarStorageRoot;
	std::filesystem::path g_NorthstarGameRoot;

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	std::filesystem::path PathFromWinrtString(winrt::hstring value)
	{
		return std::filesystem::path(std::wstring(value.c_str(), value.size()));
	}

	std::filesystem::path GetUwpLocalStoragePath()
	{
		// Cache the AppContainer location: it cannot change while the package runs.
		static const std::filesystem::path path =
			PathFromWinrtString(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path());
		return path;
	}

	std::filesystem::path GetUwpTemporaryStoragePath()
	{
		static const std::filesystem::path path =
			PathFromWinrtString(winrt::Windows::Storage::ApplicationData::Current().TemporaryFolder().Path());
		return path;
	}
#endif
} // namespace

std::string GetNorthstarPrefix()
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	return GetNorthstarStorageRoot().string();
#else
	return NORTHSTAR_FOLDER_PREFIX;
#endif
}

void SetNorthstarStorageRoot(const std::filesystem::path& root)
{
	g_NorthstarStorageRoot = root;

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// On desktop the legacy prefix and the storage root are the same location:
	// keep both in sync so that code still using GetNorthstarPrefix() agrees
	// with the paths produced by the shim.
	if (!root.empty())
		NORTHSTAR_FOLDER_PREFIX = root.string();
#endif
}

std::filesystem::path GetNorthstarStorageRoot()
{
	if (!g_NorthstarStorageRoot.empty())
		return g_NorthstarStorageRoot;

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	return GetUwpLocalStoragePath();
#else
	return std::filesystem::path(NORTHSTAR_FOLDER_PREFIX);
#endif
}

void SetNorthstarGameRoot(const std::filesystem::path& root)
{
	g_NorthstarGameRoot = root;
}

std::filesystem::path GetNorthstarGameRoot()
{
	return g_NorthstarGameRoot.empty() ? GetNorthstarStorageRoot() : g_NorthstarGameRoot;
}

std::filesystem::path ResolveNorthstarGamePath(const std::filesystem::path& relativePath)
{
	if (relativePath.is_absolute())
		throw std::invalid_argument("Northstar game paths must be relative");
	const std::filesystem::path normalised = relativePath.lexically_normal();
	for (const auto& part : normalised)
	{
		if (part == "..")
			throw std::invalid_argument("Northstar game paths must not escape the game root");
	}
	return GetNorthstarGameRoot() / normalised;
}

std::filesystem::path ResolveNorthstarPath(const std::filesystem::path& relativePath, NorthstarStorageArea area)
{
	if (relativePath.is_absolute())
		throw std::invalid_argument("Northstar storage paths must be relative");

	// Never allow a logical path to escape the storage root.
	std::filesystem::path normalised = relativePath.lexically_normal();
	for (const auto& part : normalised)
	{
		if (part == "..")
			throw std::invalid_argument("Northstar storage paths must not escape the storage root");
	}

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	std::filesystem::path root = area == NorthstarStorageArea::Temporary ? GetUwpTemporaryStoragePath() : GetNorthstarStorageRoot();
#else
	// Desktop fallback: preserve the existing profile directory layout.
	std::filesystem::path root = GetNorthstarStorageRoot();
#endif

	return root / normalised;
}

std::filesystem::path ResolveNorthstarAbsolutePath(const std::filesystem::path& path)
{
	if (path.is_absolute())
		return path.lexically_normal();

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// AppContainer has no desktop working directory. A relative path must be
	// rooted in ApplicationData rather than being resolved against the CWD.
	return ResolveNorthstarPath(path);
#else
	return std::filesystem::absolute(path);
#endif
}

void InitialiseNorthstarPrefix()
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// The UWP profile is ApplicationData. An explicit storage root supplied by
	// the host wins; otherwise default to the package's LocalFolder.
	NORTHSTAR_FOLDER_PREFIX = "";
	if (g_NorthstarStorageRoot.empty())
		g_NorthstarStorageRoot = GetUwpLocalStoragePath();
#else
	static constexpr const char* PROFILE_ARGUMENT = "-profile=";
	constexpr size_t PROFILE_ARGUMENT_LENGTH = 9;

	char* clachar = strstr(GetCommandLineA(), PROFILE_ARGUMENT);
	if (clachar && strlen(clachar) > PROFILE_ARGUMENT_LENGTH)
	{
		std::string cla = std::string(clachar);
		const size_t profileStart = PROFILE_ARGUMENT_LENGTH;

		if (cla[profileStart] != '"')
		{
			// Unquoted profile: ends at the next space.
			size_t space = cla.find(" ");
			if (space == std::string::npos)
				space = cla.size();
			NORTHSTAR_FOLDER_PREFIX = cla.substr(profileStart, space - profileStart);
		}
		else
		{
			// Quoted profile: ends at the next quote.
			size_t quote2 = cla.find('"', profileStart + 1);
			if (quote2 == std::string::npos)
			{
				// Missing closing quote: fall back to the default profile.
				NORTHSTAR_FOLDER_PREFIX = "R2Northstar";
			}
			else
				NORTHSTAR_FOLDER_PREFIX = cla.substr(profileStart + 1, quote2 - profileStart - 1);
		}
	}
	else
	{
		NORTHSTAR_FOLDER_PREFIX = "R2Northstar";
	}

	if (g_NorthstarStorageRoot.empty())
	{
		// Desktop: the profile directory is the storage root.
		g_NorthstarStorageRoot = std::filesystem::path(NORTHSTAR_FOLDER_PREFIX);
	}
	else
	{
		// A host supplied root wins over the -profile= directory, and the legacy
		// prefix is updated to match so both APIs stay consistent.
		NORTHSTAR_FOLDER_PREFIX = g_NorthstarStorageRoot.string();
	}
#endif

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// set the console title to show the current profile
	// dont do this on dedi as title contains useful information on dedi and setting title breaks it as well
	if (!IsDedicatedServer())
		SetConsoleTitleA((std::string("NorthstarLauncher | ") + NORTHSTAR_FOLDER_PREFIX).c_str());
#endif
}
