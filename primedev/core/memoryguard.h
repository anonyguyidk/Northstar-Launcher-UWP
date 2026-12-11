#pragma once

// Memory guard platform backend. The pure policy lives in memory_guard_policy.h.
// UWP samples Windows::System::MemoryManager on demand; desktop preserves the
// original allocator behavior and treats guarded optional work as allowed.

#include "core/memory_guard_policy.h"

namespace NS::MemoryGuard
{
	struct AppBudgetSample
	{
		uint64_t usage = 0;
		uint64_t limit = 0;
		bool querySucceeded = false;
	};

	struct MemoryGuardState
	{
		bool initialized = false;
		uint64_t usage = 0;
		uint64_t appLimit = 0;
		uint64_t outstandingReservations = 0;
		PressureLevel currentLevel = PressureLevel::Normal;
		PolicyThresholds thresholds {};
	};

	// UWP: queries AppMemoryUsage/AppMemoryUsageLimit and fails closed on error.
	// Desktop: returns an unsuccessful sample; desktop guarded work bypasses it.
	AppBudgetSample SampleAppBudget();

	MemoryGuardState& GetMemoryGuardState();

	// Initializes and takes the first sample. The returned decision is also a
	// startup budget sample for logging/low-limit warnings.
	GuardDecision InitialiseMemoryGuard();

	// Samples and evaluates optional work. An uninitialized or failed UWP query
	// fails closed. Desktop always allows and does not call the tier0 allocator.
	GuardDecision EvaluateCurrentGuard(uint64_t requestedBytes);

	inline bool IsLowAppLimit(uint64_t appLimit, const PolicyThresholds& thresholds = {})
	{
		return appLimit != 0 && appLimit < thresholds.LowAppLimitBytes;
	}
} // namespace NS::MemoryGuard
