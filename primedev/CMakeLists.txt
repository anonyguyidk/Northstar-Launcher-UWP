# Northstar UWP / AppContainer build gating.
#
# The packaged Xbox Dev Mode build uses a single in-process host (see
# primedev/host/uwp/UwpHost.cpp). The desktop launch/injection chain is not
# part of the UWP package:
#
#   * wsockproxy is a wsock32.dll proxy that injects an external
#     Northstar.dll into the desktop game process. An AppContainer may not
#     create processes or inject/load arbitrary DLLs.
#   * primelauncher is the desktop launcher that starts the game and loads
#     Northstar.dll from disk.
#
# Both subdirectories are therefore excluded from the UWP build; the in-process
# host loads the modules from the package install location instead.
option(NORTHSTAR_UWP "Build the UWP/AppContainer in-process host instead of the desktop launcher" OFF)

# A WindowsStore (UWP) toolchain build must never produce the desktop
# launcher/proxy targets, so select the UWP host model for it automatically.
if(CMAKE_SYSTEM_NAME STREQUAL "WindowsStore")
    set(NORTHSTAR_UWP ON CACHE BOOL "Build the UWP/AppContainer in-process host instead of the desktop launcher" FORCE)
endif()

if(NORTHSTAR_UWP)
    # UWP applications ship the dynamic CRT (VCLibs framework package); the
    # static CRT is not supported for AppContainer applications. This has to be
    # set before the Northstar target is created below.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

include(Northstar.cmake)

if(NORTHSTAR_UWP)
    # uwp_depot_downloader.cpp needs /ZW (C++/WinRT) which is incompatible with /std:c++20.
    # Create a separate object library with C++17 + /ZW to avoid flag conflicts.
    # Global CMAKE_CXX_STANDARD 20 applies to all targets, so explicitly override.
    add_library(NS_UWP_DepotDownloader OBJECT core/uwp_depot_downloader.cpp)
    set_target_properties(NS_UWP_DepotDownloader PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
    )
    # /ZW must be applied directly (not via generator expr) for NMake generator
    target_compile_options(NS_UWP_DepotDownloader PRIVATE /ZW)
    target_compile_definitions(NS_UWP_DepotDownloader PRIVATE NORTHSTAR_UWP_APPCONTAINER=1)
    target_link_libraries(NS_UWP_DepotDownloader PRIVATE windowsapp.lib runtimeobject.lib)
    target_compile_options(NS_UWP_DepotDownloader PRIVATE /DWINAPI_FAMILY=WINAPI_FAMILY_PC_APP)

    # Link the object library into NorthstarDLL
    target_link_libraries(NorthstarDLL PRIVATE NS_UWP_DepotDownloader)

    # Selects the ApplicationData-backed profile/storage code paths
    # (primedev/config/profile.h) and the UWP host entry points.
    # NORTHSTAR_UWP_APPCONTAINER is translated by config/profile.h into
    # NORTHSTAR_UWP_STORAGE_APPCONTAINER, the guard used by the UWP code paths.
    target_compile_definitions(NorthstarDLL PRIVATE NORTHSTAR_UWP_APPCONTAINER=1)

    # The UWP host is compiled into the Northstar module: the packaged shell
    # calls it directly, in-process, instead of injecting a DLL into the game.
    target_sources(NorthstarDLL PRIVATE "host/uwp/UwpHost.cpp")

    # C++/WinRT support for ApplicationData::Current().LocalFolder().
    target_link_libraries(NorthstarDLL PRIVATE windowsapp.lib runtimeobject.lib)

else()
    # Desktop-only launch/injection layers.
    add_subdirectory(primelauncher)
    add_subdirectory(wsockproxy)
endif()
