#pragma once

// Platform-independent memory guard policy.
//
// This header is intentionally free of Windows/WinRT includes so the policy
// can be compiled and unit tested with a normal host compiler (see the Slice
// 4 test harness). The platform backend that samples the real app memory
// budget lives in core/memoryguard.cpp.
//
// What this policy does NOT do:
//   * It does not track every byte the process allocates. Only explicit
//     reservations made through MemoryGuard::TryReserve are accounted for.
//   * It does not account for the closed-source engine or the Squirrel VM
//     allocator. Those allocations are external and unmeasured: the guard can
//     only reason about the app budget reported by the platform.
//   * It does not claim any Xbox/Xbox Series X|S runtime behaviour. The real
//     values reported by the platform are [Needs Verification].

#include <cstdint>
#include <algorithm>

namespace NS::MemoryGuard
{
	inline constexpr uint64_t kMiB = 1024ull * 1024ull;
	inline constexpr uint64_t kGiB = 1024ull * kMiB;

	// Pressure describes how much headroom is left below the effective app
	// ceiling. The level only relaxes once the headroom climbs back above the
	// (higher) exit thresholds, so it does not flap around a boundary.
	enum class PressureLevel
	{
		Normal = 0,
		Pressure = 1,
		Critical = 2,
		Emergency = 3
	};

	inline const char* ToString(PressureLevel level)
	{
		switch (level)
		{
		case PressureLevel::Normal:
			return "Normal";
		case PressureLevel::Pressure:
			return "Pressure";
		case PressureLevel::Critical:
			return "Critical";
		case PressureLevel::Emergency:
			return "Emergency";
		}
		return "Unknown";
	}

	struct PolicyThresholds
	{
		// Enter thresholds are expressed as free headroom below the effective
		// ceiling. The exit thresholds are deliberately higher than the enter
		// thresholds: that gap is the hysteresis band.
		uint64_t EnterPressureHeadroom = 768 * kMiB;
		uint64_t EnterCriticalHeadroom = 384 * kMiB;
		uint64_t EnterEmergencyHeadroom = 192 * kMiB;

		uint64_t ExitPressureHeadroom = 1024 * kMiB;
		uint64_t ExitCriticalHeadroom = 640 * kMiB;
		uint64_t ExitEmergencyHeadroom = 320 * kMiB;

		// A fixed reserve is kept free so optional large work can never eat
		// the whole app budget. This is a small constant, not a per byte
		// accounting of process allocations.
		uint64_t ReserveBytes = 64 * kMiB;

		// The effective ceiling caps the platform reported app limit at ~5 GB
		// even when the platform reports a bigger budget.
		uint64_t MaxEffectiveCeiling = 5 * kGiB;

		// Soft warning at 85% of the effective ceiling (~4.25 GB of 5 GB).
		uint64_t SoftWarningPercent = 85;

		// Optional large work is refused at 92% of the effective ceiling
		// (~4.6 GB of 5 GB).
		uint64_t FailClosedPercent = 92;

		// A UWP app that reports a limit below 2 GB is most likely still
		// running as an "App" instead of a "Game" in Device Portal.
		uint64_t LowAppLimitBytes = 2 * kGiB;
	};

	// Returns the effective ceiling for an app limit: the platform limit
	// capped by the policy maximum. A limit of zero is treated as invalid.
	inline uint64_t ComputeEffectiveCeiling(uint64_t appLimit, const PolicyThresholds& thresholds = {})
	{
		if (appLimit == 0)
			return thresholds.MaxEffectiveCeiling;
		return (std::min)(appLimit, thresholds.MaxEffectiveCeiling);
	}

	// Returns the pressure level for the given free headroom, taking the
	// current level into account so the level only relaxes after the headroom
	// climbed back above the matching exit threshold.
	inline PressureLevel EvaluatePressureLevel(uint64_t freeHeadroom, PressureLevel currentLevel, const PolicyThresholds& thresholds = {})
	{
		switch (currentLevel)
		{
		case PressureLevel::Normal:
			if (freeHeadroom < thresholds.EnterEmergencyHeadroom)
				return PressureLevel::Emergency;
			if (freeHeadroom < thresholds.EnterCriticalHeadroom)
				return PressureLevel::Critical;
			if (freeHeadroom < thresholds.EnterPressureHeadroom)
				return PressureLevel::Pressure;
			return PressureLevel::Normal;

		case PressureLevel::Pressure:
			if (freeHeadroom < thresholds.EnterEmergencyHeadroom)
				return PressureLevel::Emergency;
			if (freeHeadroom < thresholds.EnterCriticalHeadroom)
				return PressureLevel::Critical;
			if (freeHeadroom >= thresholds.ExitPressureHeadroom)
				return PressureLevel::Normal;
			return PressureLevel::Pressure;

		case PressureLevel::Critical:
			if (freeHeadroom < thresholds.EnterEmergencyHeadroom)
				return PressureLevel::Emergency;
			if (freeHeadroom >= thresholds.ExitCriticalHeadroom)
				return PressureLevel::Pressure;
			return PressureLevel::Critical;

		case PressureLevel::Emergency:
			if (freeHeadroom >= thresholds.ExitEmergencyHeadroom)
				return PressureLevel::Critical;
			return PressureLevel::Emergency;
		}
		return PressureLevel::Emergency;
	}

	// Percentage comparison that cannot overflow.
	inline bool IsAtOrAbovePercent(uint64_t usage, uint64_t ceiling, uint64_t percent)
	{
		if (ceiling == 0)
			return false;
		if (percent == 0)
			return true;
		// The policy uses percentages in [0, 100]. Compute
		// ceil(ceiling * percent / 100) without overflowing uint64_t.
		if (percent > 100)
			return false;
		const uint64_t whole = ceiling / 100;
		const uint64_t remainder = ceiling % 100;
		const uint64_t threshold = whole * percent + (remainder * percent + 99) / 100;
		return usage >= threshold;
	}

	struct GuardDecision
	{
		// True when the requested optional allocation may proceed.
		bool bAllow = false;

		// True when the soft warning threshold was crossed.
		bool bWarn = false;

		// True when the decision was made without a usable budget: the
		// platform query failed or reported an unusable limit. Optional
		// large work is refused in that case (fail closed).
		bool bFailClosed = false;

		// True when the usage crossed the hard percentage at which optional
		// large work is refused.
		bool bHardStop = false;

		PressureLevel Level = PressureLevel::Emergency;
		uint64_t EffectiveCeiling = 0;
		uint64_t Usage = 0;
		uint64_t FreeHeadroom = 0;

		// Headroom that optional large work may still use, after the fixed
		// reserve and the outstanding reservations were subtracted.
		uint64_t AvailableBytes = 0;
	};

	// Evaluates one sample against the policy.
	//
	// querySucceeded=false means the platform budget could not be queried:
	// the decision is fail closed (no optional large work is allowed).
	inline GuardDecision EvaluateGuard(
		bool querySucceeded,
		uint64_t usage,
		uint64_t appLimit,
		uint64_t requestedBytes,
		PressureLevel currentLevel,
		uint64_t outstandingReservations = 0,
		const PolicyThresholds& thresholds = {})
	{
		GuardDecision decision {};
		decision.EffectiveCeiling = ComputeEffectiveCeiling(appLimit, thresholds);
		decision.Usage = usage;
		decision.FreeHeadroom = (decision.EffectiveCeiling > usage + outstandingReservations)
									? (decision.EffectiveCeiling - usage - outstandingReservations)
									: 0;

		// Fail closed if platform query failed
		if (!querySucceeded)
		{
			decision.bFailClosed = true;
			decision.bHardStop = true;
			decision.Level = PressureLevel::Emergency;
			decision.AvailableBytes = 0;
			decision.bAllow = false;
			return decision;
		}

		// Apply the fixed reserve first
		uint64_t headroomAfterReserve =
			(decision.FreeHeadroom > thresholds.ReserveBytes) ? (decision.FreeHeadroom - thresholds.ReserveBytes) : 0;

		// Hard stop: if current usage (including outstanding) already exceeds
		// the fail-closed percentage, refuse optional work immediately.
		if (IsAtOrAbovePercent(usage + outstandingReservations, decision.EffectiveCeiling, thresholds.FailClosedPercent))
		{
			decision.bHardStop = true;
			decision.bAllow = false;
			decision.Level = PressureLevel::Emergency;
			decision.AvailableBytes = 0;
			return decision;
		}

		// Soft warning: if current usage (including outstanding + requested)
		// crosses the soft warning threshold, warn but still allow if it fits.
		bool wouldCrossSoftWarning =
			IsAtOrAbovePercent(usage + outstandingReservations + requestedBytes, decision.EffectiveCeiling, thresholds.SoftWarningPercent);

		// Check if the requested bytes fit within available headroom (after reserve)
		if (requestedBytes > headroomAfterReserve)
		{
			decision.bAllow = false;
			decision.bWarn = IsAtOrAbovePercent(usage + outstandingReservations, decision.EffectiveCeiling, thresholds.SoftWarningPercent);
			decision.Level = PressureLevel::Critical;
			decision.AvailableBytes = headroomAfterReserve;
			return decision;
		}

		// Allocation fits — allow it
		decision.bAllow = true;
		decision.bWarn = wouldCrossSoftWarning;
		decision.Level = PressureLevel::Normal;

		// Check if we crossed into a higher pressure level
		uint64_t newFreeHeadroom = (decision.FreeHeadroom > requestedBytes) ? (decision.FreeHeadroom - requestedBytes) : 0;
		decision.Level = EvaluatePressureLevel(newFreeHeadroom, currentLevel, thresholds);

		return decision;
	}

	// Checked multiplication for allocation sizes. Returns false when the
	// product would overflow, so callers can fail safely instead of
	// allocating a truncated size.
	inline bool CheckedMultiply(uint64_t count, uint64_t size, uint64_t& result)
	{
		if (count != 0 && size > UINT64_MAX / count)
			return false;

		result = count * size;
		return true;
	}
} // namespace NS::MemoryGuard
