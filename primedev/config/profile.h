#pragma once

// winapifamily.h provides WINAPI_FAMILY / WINAPI_FAMILY_PC_APP without
// pulling the whole Windows SDK surface into every consumer of this header.
#if defined(_WIN32)
#include <winapifamily.h>
#endif

#include <filesystem>
#include <string>

// UWP/AppContainer build detection.
//
// The packaged build is selected either explicitly (the UWP CMake target
// defines NORTHSTAR_UWP_APPCONTAINER) or through the Windows SDK API family:
// MSVC /ZW selects WINAPI_FAMILY_PC_APP, the Xbox GDK selects
// WINAPI_FAMILY_GAMES. windows.h (and therefore winapifamily.h) must be
// included before this header for the SDK based detection to work.
// Respect explicit definition from command line or build system.
// Only define if not already explicitly set on command line.
#if !defined(NORTHSTAR_UWP_APPCONTAINER) && !defined(NORTHSTAR_UWP_STORAGE_APPCONTAINER)
#if (defined(WINAPI_FAMILY) && defined(WINAPI_FAMILY_PC_APP) && WINAPI_FAMILY == WINAPI_FAMILY_PC_APP) ||                                  \
	(defined(WINAPI_FAMILY) && defined(WINAPI_FAMILY_GAMES) && WINAPI_FAMILY == WINAPI_FAMILY_GAMES)
#define NORTHSTAR_UWP_APPCONTAINER 1
#define NORTHSTAR_UWP_STORAGE_APPCONTAINER 1
#endif
#endif

// The desktop profile prefix. In the UWP build this stays an empty sentinel:
// the storage root is kept separately and points at ApplicationData.
extern std::string NORTHSTAR_FOLDER_PREFIX;

enum class NorthstarStorageArea
{
	Local,
	Temporary
};

void InitialiseNorthstarPrefix();
std::string GetNorthstarPrefix();

// UWP hosts may override the storage root during initialisation. On desktop
// this is the -profile= directory (or the default R2Northstar profile).
// Under UWP it defaults to ApplicationData::Current().LocalFolder().Path().
void SetNorthstarStorageRoot(const std::filesystem::path& root);
std::filesystem::path GetNorthstarStorageRoot();

// Separate external game/depot root. Profile, tokens, logs, and resume manifests
// remain in ApplicationData LocalState; large game files are never redirected there.
void SetNorthstarGameRoot(const std::filesystem::path& root);
std::filesystem::path GetNorthstarGameRoot();
std::filesystem::path ResolveNorthstarGamePath(const std::filesystem::path& relativePath);

// Resolves a logical, relative Northstar path (for example "logs",
// "save_data", or "enabledmods.json") to an absolute storage location. The
// desktop fallback retains the old NORTHSTAR_FOLDER_PREFIX behaviour.
std::filesystem::path
ResolveNorthstarPath(const std::filesystem::path& relativePath, NorthstarStorageArea area = NorthstarStorageArea::Local);

// Makes a path absolute without consulting the process current directory in
// the UWP build. The desktop fallback retains std::filesystem::absolute().
std::filesystem::path ResolveNorthstarAbsolutePath(const std::filesystem::path& path);
