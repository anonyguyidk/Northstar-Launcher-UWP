#pragma once

#include "UwpLauncherConfig.h"
#include "core/memory_guard_policy.h"

#include <string>
#include <string_view>

namespace northstar::uwp
{
	struct GameFolderPreflightInput
	{
		std::string storagePath;
		std::string depotTarget;
		std::string packagedNorthstarPath;
		bool storageExists = false;
		bool storageIsDirectory = false;
		bool depotExists = false;
		bool depotIsDirectory = false;
		bool packagedNorthstarExists = false;
		bool gameExecutableExists = false;
	};

	struct PreflightDecision
	{
		bool ready = false;
		std::string detail;
	};

	inline PreflightDecision EvaluateLoadPreflight(GameFolderPreflightInput const& input)
	{
		if (!IsSafeStoragePath(input.storagePath))
			return {false, "PREFLIGHT: SELECT A VALID EXTERNAL GAME FOLDER"};
		if (!input.storageExists || !input.storageIsDirectory)
			return {false, "PREFLIGHT: GAME FOLDER IS UNAVAILABLE"};
		if (!IsSafeStoragePath(input.depotTarget) || !WindowsPathEqualOrChild(input.depotTarget, input.storagePath))
			return {false, "PREFLIGHT: DEPOT TARGET IS OUTSIDE THE GAME FOLDER"};
		if (!input.depotExists || !input.depotIsDirectory)
			return {false, "PREFLIGHT: DEPOT TARGET IS NOT A DIRECTORY"};
		if (input.packagedNorthstarPath.empty() || !input.packagedNorthstarExists)
			return {false, "PREFLIGHT: PACKAGED NORTHSTARDLL.DLL IS MISSING"};
		return {true, "PREFLIGHT: GAME FOLDER + PACKAGED DLL READY"};
	}

	inline PreflightDecision EvaluateLaunchPreflight(GameFolderPreflightInput const& input)
	{
		auto decision = EvaluateLoadPreflight(input);
		if (!decision.ready)
			return decision;
		if (!input.gameExecutableExists)
			return {false, "PREFLIGHT: TITANFALL2.EXE IS NOT PRESENT IN THE DEPOT TARGET"};
		return {true, "PREFLIGHT: GAME EXECUTABLE + RUNTIME READY"};
	}

	inline bool ShouldSafeAbortRuntime(NS::MemoryGuard::GuardDecision const& decision)
	{
		return !decision.bAllow || decision.bFailClosed || decision.bHardStop ||
			   decision.Level == NS::MemoryGuard::PressureLevel::Emergency;
	}
} // namespace northstar::uwp
