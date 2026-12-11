#include "core/memoryguard.h"
#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
#include <winrt/Windows.System.h>
#endif

namespace NS::MemoryGuard
{
	static MemoryGuardState g_state;

#if defined(NORTHSTAR_UWP_STORAGE_APPCONTAINER)
	static GuardDecision SampleAndEvaluate(uint64_t requestedBytes)
	{
		const AppBudgetSample sample = SampleAppBudget();
		g_state.usage = sample.usage;
		g_state.appLimit = sample.limit;
		GuardDecision decision = EvaluateGuard(
			sample.querySucceeded,
			sample.usage,
			sample.limit,
			requestedBytes,
			g_state.currentLevel,
			g_state.outstandingReservations,
			g_state.thresholds);
		g_state.currentLevel = decision.Level;
		return decision;
	}
#else
	// Desktop: never called, but defined to satisfy cross-platform builds
	[[maybe_unused]] static GuardDecision SampleAndEvaluate(uint64_t)
	{
		return GuardDecision {};
	}
#endif

	AppBudgetSample SampleAppBudget()
	{
		AppBudgetSample result {};
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
		try
		{
			result.limit = static_cast<uint64_t>(winrt::Windows::System::MemoryManager::AppMemoryUsageLimit());
			result.usage = static_cast<uint64_t>(winrt::Windows::System::MemoryManager::AppMemoryUsage());
			result.querySucceeded = result.limit != 0;
		}
		catch (...)
		{
			result = {};
		}
#endif
		return result;
	}

	MemoryGuardState& GetMemoryGuardState()
	{
		return g_state;
	}

	GuardDecision InitialiseMemoryGuard()
	{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
		g_state.initialized = true;
		g_state.outstandingReservations = 0;
		g_state.currentLevel = PressureLevel::Normal;
		return SampleAndEvaluate(0);
#else
		g_state.initialized = true;
		GuardDecision decision {};
		decision.bAllow = true;
		decision.Level = PressureLevel::Normal;
		decision.EffectiveCeiling = UINT64_MAX;
		return decision;
#endif
	}

	GuardDecision EvaluateCurrentGuard(uint64_t requestedBytes)
	{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
		if (!g_state.initialized)
		{
			GuardDecision decision {};
			decision.bFailClosed = true;
			decision.bHardStop = true;
			decision.Level = PressureLevel::Emergency;
			return decision;
		}
		return SampleAndEvaluate(requestedBytes);
#else
		(void)requestedBytes;
		GuardDecision decision {};
		decision.bAllow = true;
		decision.Level = PressureLevel::Normal;
		decision.EffectiveCeiling = UINT64_MAX;
		return decision;
#endif
	}
} // namespace NS::MemoryGuard
