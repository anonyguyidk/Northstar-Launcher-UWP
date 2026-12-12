#include "logging/logging.h"
#include "logging/crashhandler.h"
#include "core/memalloc.h"
#include "core/vanilla.h"
#include "config/profile.h"
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
#include "host/uwp/UwpStartupTrace.h"
#endif
#include "plugins/plugins.h"
#include "plugins/pluginmanager.h"
#include "util/version.h"
#include "util/wininfo.h"
#include "squirrel/squirrel.h"
#include "server/serverpresence.h"

#include "windows/libsys.h"

#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include "rapidjson/error/en.h"

#include <string.h>
#include <filesystem>

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
	NOTE_UNUSED(hModule);
	NOTE_UNUSED(lpReserved);
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	__try
	{
#endif
		switch (ul_reason_for_call)
		{
		case DLL_PROCESS_ATTACH:
			g_NorthstarModule = hModule;
			break;
		case DLL_THREAD_ATTACH:
		case DLL_THREAD_DETACH:
		case DLL_PROCESS_DETACH:
			break;
		}
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	}
	__except (northstar::uwp::WriteExceptionTrace("NorthstarDLL DllMain", GetExceptionInformation()))
	{
		return FALSE;
	}
#endif

	return TRUE;
}

bool InitialiseNorthstar()
{
	static bool bInitialised = false;
	if (bInitialised)
		return false;

	bInitialised = true;

	InitialiseNorthstarPrefix();

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// initialise the console if needed (-northstar needs this)
	// UWP/AppContainer builds have no console (AllocConsole/FreeConsole and the
	// console mode APIs are not available), so this desktop-only path is
	// skipped there.
	InitialiseConsole();
#else
	// No console in the packaged build: do not emit ANSI escape sequences.
	g_bSpdLog_UseAnsiColor = false;
#endif
	// initialise logging before most other things so that they can use spdlog and it have the proper formatting
	InitialiseLogging();
	InitialiseVersion();
	CreateLogFiles();

	g_pCrashHandler = new CCrashHandler();
	bool bAllFatal = strstr(GetCommandLineA(), "-crash_handle_all") != NULL;
	g_pCrashHandler->SetAllFatal(bAllFatal);

	// determine if we are in vanilla-compatibility mode
	g_pVanillaCompatibility = new VanillaCompatibility();
	g_pVanillaCompatibility->SetVanillaCompatibility(strstr(GetCommandLineA(), "-vanilla") != NULL);

	// Write launcher version to log
	StartupLog();

	// Init minhook. UWP fails closed so the shell can remain in diagnostic UI.
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	if (!HookSys_Init())
		return false;
#else
	(void)HookSys_Init();
#endif

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// Init loadlibrary callbacks
	//
	// UWP/AppContainer builds skip this: the loader hooks detour
	// LoadLibraryA/ExA/W/ExW, which are not part of the UWP API set, and the
	// packaged host loads its modules from the package install location
	// instead of loading external DLLs at runtime.
	LibSys_Init();
#endif

	g_pServerPresence = new ServerPresenceManager();

	g_pPluginManager = new PluginManager();
	g_pPluginManager->LoadPlugins();

	g_pSquirrel.InitialiseSquirrelManagers();

#ifndef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// Fix some users' failure to connect to respawn datacenters
	// Process environment mutation is restricted in an AppContainer, so this
	// desktop-only tweak is skipped in the packaged UWP build.
	SetEnvironmentVariableA("OPENSSL_ia32cap", "~0x200000200000000");
#endif

	curl_global_init_mem(CURL_GLOBAL_DEFAULT, _malloc_base, _free_base, _realloc_base, _strdup_base, _calloc_base);

	// run callbacks for any libraries that are already loaded by now
	CallAllPendingDLLLoadCallbacks();

	return true;
}
