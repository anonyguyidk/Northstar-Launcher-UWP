# Northstar UWP / AppContainer build gating.
#
# The packaged Xbox Dev Mode build uses a single in-process host (see primedev/host/uwp/UwpHost.cpp). The desktop
# launch/injection chain is not part of the UWP package:
#
# * wsockproxy is a wsock32.dll proxy that injects an external Northstar.dll into the desktop game process. An
#   AppContainer may not create processes or inject/load arbitrary DLLs.
# * primelauncher is the desktop launcher that starts the game and loads Northstar.dll from disk.
#
# Both subdirectories are therefore excluded from the UWP build; the in-process host loads the modules from the package
# install location instead.
option(
    NORTHSTAR_UWP
    "Build the UWP/AppContainer in-process host instead of the desktop launcher"
    OFF
    )
option(
    NORTHSTAR_UWP_HOST_ONLY
    "Keep the UWP shell alive without loading NorthstarDLL or initializing game hooks"
    OFF
    )

# A WindowsStore (UWP) toolchain build must never produce the desktop launcher/proxy targets, so select the UWP host
# model for it automatically.
if(CMAKE_SYSTEM_NAME
   STREQUAL
   "WindowsStore"
   )
    set(NORTHSTAR_UWP
        ON
        CACHE BOOL
              "Build the UWP/AppContainer in-process host instead of the desktop launcher"
              FORCE
        )
endif()

if(NORTHSTAR_UWP)
    # UWP applications ship the dynamic CRT (VCLibs framework package); the static CRT is not supported for AppContainer
    # applications. This has to be set before the Northstar target is created below.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

include(Northstar.cmake)

if(NORTHSTAR_UWP)
    # The desktop module definition stamps the legacy dedicated.dll name into the import library. Keep the UWP import
    # library consistent with the packaged NorthstarDLL.dll name for any static consumers.
    set_source_files_properties("Northstar.def" PROPERTIES HEADER_FILE_ONLY TRUE)
    target_sources(NorthstarDLL PRIVATE "NorthstarUwp.def")

    # Selects the ApplicationData-backed profile/storage code paths (primedev/config/profile.h) and the UWP host entry
    # points. NORTHSTAR_UWP_APPCONTAINER is translated by config/profile.h into NORTHSTAR_UWP_STORAGE_APPCONTAINER, the
    # guard used by the UWP code paths. uwp_depot_downloader.cpp uses the standard C++/WinRT <winrt/...> projection
    # headers, so it stays on the project's C++20 settings without the incompatible /ZW (C++/CX) compiler option.
    target_compile_definitions(
        NorthstarDLL PRIVATE NORTHSTAR_UWP_STORAGE_APPCONTAINER=1 WINAPI_FAMILY=WINAPI_FAMILY_PC_APP
        )

    # The UWP host is compiled into the Northstar module: the packaged shell calls it directly, in-process, instead of
    # injecting a DLL into the game.
    target_sources(NorthstarDLL PRIVATE "host/uwp/UwpHost.cpp")

    # C++/WinRT support for ApplicationData::Current().LocalFolder().
    target_link_libraries(NorthstarDLL PRIVATE windowsapp.lib runtimeobject.lib)

    # UWP host executable: the packaged app entry point that loads NorthstarDLL in-process.
    add_executable(
        NorthstarUwpHost
        "host/uwp/UwpApp.cpp"
        "host/uwp/UwpFramePresenter.cpp"
        "host/uwp/UwpCredentialStore.cpp"
        "host/uwp/UwpCredentialStoreDpapi.cpp"
        "host/uwp/UwpStorageScanner.cpp"
        "host/uwp/UwpLanTokenPortal.cpp"
        "host/uwp/LogUploader.cpp"
        "core/uwp_auth_loader.cpp"
        "core/uwp_depot_downloader.cpp"
        # Native Steam depot download transport. The UWP build uses the
        # Windows.Web.Http / Windows.Networking.Sockets implementations.
        "core/steam_crypto.cpp"
        "core/steam_rsa.cpp"
        "core/steam_protobuf.cpp"
        "core/steam_deflate.cpp"
        "core/steam_lzma.cpp"
        "core/steam_zip.cpp"
        "core/steam_zstd.cpp"
        "core/steam_socket.cpp"
        "core/steam_pics_parser.cpp"
        "core/steam_cm_client.cpp"
        "core/steam_manifest_parser.cpp"
        "core/steam_chunk_transform.cpp"
        "core/steam_cdn_client.cpp"
        "core/steam_http_winrt.cpp"
        "core/steam_http_curl.cpp"
        "core/steam_depot_transport.cpp"
        "core/memoryguard.cpp"
        "config/profile.cpp"
        )
    target_compile_definitions(
        NorthstarUwpHost PRIVATE NORTHSTAR_UWP_STORAGE_APPCONTAINER=1 WINAPI_FAMILY=WINAPI_FAMILY_PC_APP
        )
    if(NORTHSTAR_UWP_HOST_ONLY)
        target_compile_definitions(NorthstarUwpHost PRIVATE NORTHSTAR_UWP_HOST_ONLY=1)
    endif()
    # Load NorthstarDLL explicitly after the entry/window traces. No static import means host-only mode can run without
    # it.
    target_link_libraries(
        NorthstarUwpHost
        PRIVATE windowsapp.lib
                runtimeobject.lib
                d3d11.lib
                dxgi.lib
                d3dcompiler.lib
                xinputuap.lib
                ws2_32.lib
                bcrypt.lib
                iphlpapi.lib
        )
    # Required for Xbox Dev Mode UWP activation: stamp the PE as an AppContainer executable, matching a Visual Studio
    # UWP build. Without this the shell can fail before wWinMain and before the LocalFolder entry trace is created.
    target_link_options(
        NorthstarUwpHost
        PRIVATE
        /APPCONTAINER
        /DEBUG
        )
    # Ensure the EXE is placed alongside the DLL in the build output
    set_target_properties(
        NorthstarUwpHost
        PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/game"
                   RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/game"
                   RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/game"
                   # UWP apps use wWinMain entry point with WINDOWS subsystem
                   LINK_FLAGS "/SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup"
        )

else()
    # Desktop-only launch/injection layers.
    add_subdirectory(primelauncher)
    add_subdirectory(wsockproxy)

    # C++/WinRT support for steam_socket.cpp and steam_http_winrt.cpp on Windows desktop builds. These files use WinRT
    # projection types (StreamSocket, HttpClient) that require the WinRT activation runtime provided by windowsapp.lib.
    if(WIN32)
        target_link_libraries(NorthstarDLL PRIVATE windowsapp.lib runtimeobject.lib)
    endif()
endif()
