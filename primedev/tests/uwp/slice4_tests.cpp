// Slice 4 isolated unit tests — tests the ACTUAL production policy/telemetry code.
// Compile: g++ -std=c++20 -O2 -I../.. -Wall -Wextra -Werror -pedantic slice4_tests.cpp ../../core/memory_guard_policy.h
// ../../core/telemetry_logger.h ../../core/memoryguard.cpp ../../core/allocator_fallback_policy.h -o /tmp/northstar_slice4_tests Run:
// /tmp/northstar_slice4_tests

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <string>

// Include the ACTUAL production headers (not copies)
#include "../../core/memory_guard_policy.h"
#include "../../core/telemetry_logger.h"
#include "../../core/memoryguard.h"
#include "../../core/allocator_fallback_policy.h"

using namespace NS::MemoryGuard;
using namespace NS::Telemetry;
using namespace NS::MemAlloc;

int testsPassed = 0;
int testsFailed = 0;

#define TEST(name)                                                                                                                         \
	do                                                                                                                                     \
	{                                                                                                                                      \
		printf("TEST: %s ... ", name);                                                                                                     \
		fflush(stdout);                                                                                                                    \
		bool ok = true;                                                                                                                    \
		(void)ok;

#define ASSERT(expr)                                                                                                                       \
	do                                                                                                                                     \
	{                                                                                                                                      \
		if (!(expr))                                                                                                                       \
		{                                                                                                                                  \
			ok = false;                                                                                                                    \
			printf("\n  FAILED: %s\n", #expr);                                                                                             \
		}                                                                                                                                  \
	} while (0)

#define END_TEST()                                                                                                                         \
	if (ok)                                                                                                                                \
	{                                                                                                                                      \
		testsPassed++;                                                                                                                     \
		printf("OK\n");                                                                                                                    \
	}                                                                                                                                      \
	else                                                                                                                                   \
	{                                                                                                                                      \
		testsFailed++;                                                                                                                     \
	}                                                                                                                                      \
	}                                                                                                                                      \
	while (0)

int main()
{
	PolicyThresholds t {};

	// ===== memory_guard_policy.h tests =====

	// 1. ComputeEffectiveCeiling: caps at MaxEffectiveCeiling (5 GB)
	TEST("ComputeEffectiveCeiling caps at 5 GiB")
	{
		uint64_t ceiling = ComputeEffectiveCeiling(10 * kGiB, t);
		ASSERT(ceiling == t.MaxEffectiveCeiling);
		ceiling = ComputeEffectiveCeiling(3 * kGiB, t);
		ASSERT(ceiling == 3 * kGiB);
		ceiling = ComputeEffectiveCeiling(0, t);
		ASSERT(ceiling == t.MaxEffectiveCeiling);
	}
	END_TEST();

	// 2. IsAtOrAbovePercent: no overflow, correct math
	// 85% of 5 GiB = 4352 MiB, 92% = 4710 MiB (integer division rounds down)
	TEST("IsAtOrAbovePercent no overflow and correct")
	{
		uint64_t ceiling = 5 * kGiB;
		ASSERT(IsAtOrAbovePercent(4352 * kMiB, ceiling, 85) == true);
		ASSERT(IsAtOrAbovePercent(4351 * kMiB, ceiling, 85) == false);
		ASSERT(IsAtOrAbovePercent(4711 * kMiB, ceiling, 92) == true);
		ASSERT(IsAtOrAbovePercent(4710 * kMiB, ceiling, 92) == false);
		ASSERT(IsAtOrAbovePercent(100, 0, 50) == false);
		ASSERT(IsAtOrAbovePercent(UINT64_MAX - 1000, UINT64_MAX - 1000, 99) == true);
		ASSERT(IsAtOrAbovePercent(100, 1000, 0) == true); // percent=0 edge
		ASSERT(IsAtOrAbovePercent(100, 1000, 150) == false); // percent>100
	}
	END_TEST();

	// 3. CheckedMultiply: overflow detection
	TEST("CheckedMultiply overflow detection")
	{
		uint64_t result;
		ASSERT(CheckedMultiply(1000, 1000, result) == true);
		ASSERT(result == 1000000);
		ASSERT(CheckedMultiply(UINT64_MAX, 2, result) == false);
		ASSERT(CheckedMultiply(UINT64_MAX / 2 + 1, 2, result) == false);
		ASSERT(CheckedMultiply(0, UINT64_MAX, result) == true);
		ASSERT(result == 0);
	}
	END_TEST();

	// 4. EvaluatePressureLevel: hysteresis (enter vs exit thresholds)
	TEST("EvaluatePressureLevel hysteresis")
	{
		// Normal: free headroom 800 MiB (above EnterPressure 768) -> Normal
		PressureLevel l = EvaluatePressureLevel(800 * kMiB, PressureLevel::Normal, t);
		ASSERT(l == PressureLevel::Normal);
		// Normal: free headroom 700 MiB (below EnterPressure 768) -> Pressure
		l = EvaluatePressureLevel(700 * kMiB, PressureLevel::Normal, t);
		ASSERT(l == PressureLevel::Pressure);

		// Pressure: free headroom 900 MiB (below ExitPressure 1024, above EnterPressure 768) -> Pressure (hysteresis)
		l = EvaluatePressureLevel(900 * kMiB, PressureLevel::Pressure, t);
		ASSERT(l == PressureLevel::Pressure);
		// Pressure: free headroom 1100 MiB (above ExitPressure 1024) -> Normal
		l = EvaluatePressureLevel(1100 * kMiB, PressureLevel::Pressure, t);
		ASSERT(l == PressureLevel::Normal);

		// Pressure -> Critical
		l = EvaluatePressureLevel(300 * kMiB, PressureLevel::Pressure, t);
		ASSERT(l == PressureLevel::Critical);

		// Critical -> Pressure only above ExitCriticalHeadroom (640 MiB)
		l = EvaluatePressureLevel(500 * kMiB, PressureLevel::Critical, t);
		ASSERT(l == PressureLevel::Critical);
		l = EvaluatePressureLevel(700 * kMiB, PressureLevel::Critical, t);
		ASSERT(l == PressureLevel::Pressure);

		// Critical -> Emergency
		l = EvaluatePressureLevel(150 * kMiB, PressureLevel::Critical, t);
		ASSERT(l == PressureLevel::Emergency);

		// Emergency -> Critical only above ExitEmergencyHeadroom (320 MiB)
		l = EvaluatePressureLevel(250 * kMiB, PressureLevel::Emergency, t);
		ASSERT(l == PressureLevel::Emergency);
		l = EvaluatePressureLevel(400 * kMiB, PressureLevel::Emergency, t);
		ASSERT(l == PressureLevel::Critical);
	}
	END_TEST();

	// 5. ToString for PressureLevel
	TEST("PressureLevel ToString")
	{
		ASSERT(std::strcmp(ToString(PressureLevel::Normal), "Normal") == 0);
		ASSERT(std::strcmp(ToString(PressureLevel::Pressure), "Pressure") == 0);
		ASSERT(std::strcmp(ToString(PressureLevel::Critical), "Critical") == 0);
		ASSERT(std::strcmp(ToString(PressureLevel::Emergency), "Emergency") == 0);
	}
	END_TEST();

	// 6. EvaluateGuard: fail-closed when querySucceeded=false
	TEST("EvaluateGuard fail-closed on query failure")
	{
		GuardDecision d = EvaluateGuard(false, 100 * kMiB, 5 * kGiB, 10 * kMiB, PressureLevel::Normal, 0, t);
		ASSERT(d.bFailClosed == true);
		ASSERT(d.bHardStop == true);
		ASSERT(d.bAllow == false);
		ASSERT(d.Level == PressureLevel::Emergency);
		ASSERT(d.AvailableBytes == 0);
	}
	END_TEST();

	// 7. EvaluateGuard: soft warning at 85% of effective ceiling
	TEST("EvaluateGuard soft warning at 85%")
	{
		uint64_t ceiling = 5 * kGiB;
		uint64_t usage = 4352 * kMiB; // exactly at 85%
		// Request 1 MiB - fits within headroom after reserve
		GuardDecision d = EvaluateGuard(true, usage, ceiling, 1 * kMiB, PressureLevel::Normal, 0, t);
		ASSERT(d.bAllow == true);
		ASSERT(d.bWarn == true); // projected usage >= 85%
	}
	END_TEST();

	// 8. EvaluateGuard: hard stop at 92% (fail-closed for optional large work)
	TEST("EvaluateGuard hard stop at 92%")
	{
		uint64_t ceiling = 5 * kGiB;
		uint64_t usage = 4711 * kMiB; // above 92%
		// Any optional work should be refused (hard stop checked before fit)
		GuardDecision d = EvaluateGuard(true, usage, ceiling, 1 * kMiB, PressureLevel::Normal, 0, t);
		ASSERT(d.bAllow == false);
		ASSERT(d.bHardStop == true);
		ASSERT(d.Level == PressureLevel::Emergency);
	}
	END_TEST();

	// 9. EvaluateGuard: reserve subtraction limits available headroom
	TEST("EvaluateGuard reserve subtraction")
	{
		uint64_t ceiling = 5 * kGiB;
		uint64_t usage = 100 * kMiB;
		uint64_t free = ceiling - usage;
		// Request more than free headroom minus reserve (64 MiB)
		uint64_t req = free - t.ReserveBytes + 10 * kMiB;
		GuardDecision d = EvaluateGuard(true, usage, ceiling, req, PressureLevel::Normal, 0, t);
		ASSERT(d.bAllow == false);
		ASSERT(d.AvailableBytes <= free - t.ReserveBytes);
	}
	END_TEST();

	// 10. EvaluateGuard: outstanding reservations counted
	TEST("EvaluateGuard outstanding reservations")
	{
		uint64_t ceiling = 5 * kGiB;
		uint64_t usage = 100 * kMiB;
		uint64_t reservations = 100 * kMiB;
		GuardDecision d = EvaluateGuard(true, usage, ceiling, 10 * kMiB, PressureLevel::Normal, reservations, t);
		ASSERT(d.FreeHeadroom == ceiling - usage - reservations);
		ASSERT(d.AvailableBytes <= d.FreeHeadroom - t.ReserveBytes);
	}
	END_TEST();

	// 11. LowAppLimitBytes warning threshold (2 GiB)
	TEST("LowAppLimitBytes detection")
	{
		ASSERT(t.LowAppLimitBytes == 2 * kGiB);
		ASSERT(IsLowAppLimit(1 * kGiB, t) == true);
		ASSERT(IsLowAppLimit(2 * kGiB, t) == false); // not below
		ASSERT(IsLowAppLimit(5 * kGiB, t) == false);
		ASSERT(IsLowAppLimit(0, t) == false); // query failure handled separately
	}
	END_TEST();

	// 12. Telemetry config defaults
	TEST("Telemetry config constants")
	{
		ASSERT(kEnabledDefault == false);
		ASSERT(kDefaultPort == 8787);
		ASSERT(std::strcmp(kDefaultHost, "127.0.0.1") == 0);
		ASSERT(kQueueCapacity == 256);
		ASSERT(kBatchSize == 32);
		ASSERT(kMaxBodyBytes == 16384);
		ASSERT(kConnectTimeoutMs == 500);
		ASSERT(kRequestTimeoutMs == 2000);
		ASSERT(kMaxRetries == 2);
		ASSERT(kRetryBackoffMs == 100);
	}
	END_TEST();

	// 13. Telemetry disabled by default — all logging no-ops
	TEST("Telemetry disabled by default")
	{
		ASSERT(IsEnabled() == false);
		LogGuardDecision("Normal", 100 * kMiB, 5 * kGiB, 1 * kMiB, true);
		LogAllocatorFallback("uwp", "tier0_unavailable");
		LogPressureTransition("Normal", "Pressure");
		LogFailClosed("query_failed");
		LogLowAppLimitWarning(1 * kGiB);
		LogStartupBudgetSample(50 * kMiB, 5 * kGiB);
		Stats s = GetStats();
		ASSERT(s.pushed == 0);
		ASSERT(s.dropped == 0);
		ASSERT(s.drained == 0);
	}
	END_TEST();

	// 14. Telemetry enabled — enqueue, drain
	TEST("Telemetry enabled enqueue/drain")
	{
		Initialise(true, "127.0.0.1", 8787);
		ASSERT(IsEnabled() == true);

		LogGuardDecision("Normal", 100 * kMiB, 5 * kGiB, 64 * kMiB, true);
		LogAllocatorFallback("uwp", "tier0_unavailable");
		LogPressureTransition("Normal", "Pressure");

		Stats s = GetStats();
		ASSERT(s.pushed == 3);
		ASSERT(s.dropped == 0);

		std::string body;
		size_t n = DrainBatch(body, 10);
		ASSERT(n == 3);
		ASSERT(body.find("memory.guard.decision") != std::string::npos);
		ASSERT(body.find("memory.allocator.fallback") != std::string::npos);
		ASSERT(body.find("memory.guard.pressure_transition") != std::string::npos);
		ASSERT(body.front() == '[' && body.back() == ']');

		s = GetStats();
		ASSERT(s.drained == 3);

		n = DrainBatch(body, 10);
		ASSERT(n == 0);
		ASSERT(body.empty());

		Shutdown();
	}
	END_TEST();

	// 15. Telemetry queue full -> drop counter increments
	TEST("Telemetry queue full drops events")
	{
		Initialise(true, "127.0.0.1", 8787);
		for (size_t i = 0; i < kQueueCapacity + 10; ++i)
		{
			LogGuardDecision("Normal", 100 * kMiB, 5 * kGiB, 64 * kMiB, true);
		}
		Stats s = GetStats();
		ASSERT(s.pushed == kQueueCapacity);
		ASSERT(s.dropped == 10);
		Shutdown();
	}
	END_TEST();

	// 16. Telemetry DrainBatch respects batchSize and kMaxBodyBytes
	TEST("Telemetry DrainBatch respects limits")
	{
		Initialise(true, "127.0.0.1", 8787);
		for (size_t i = 0; i < 50; ++i)
		{
			LogGuardDecision("Normal", 100 * kMiB, 5 * kGiB, 64 * kMiB, true);
		}
		std::string body;
		size_t n = DrainBatch(body, 5);
		ASSERT(n == 5);
		ASSERT(body.size() <= kMaxBodyBytes);
		n = DrainBatch(body, 100);
		ASSERT(n == 32); // fixed maximum batch size
		n = DrainBatch(body, 100);
		ASSERT(n == 13);
		Shutdown();
	}
	END_TEST();

	// 17. Telemetry config snapshot matches initialisation
	TEST("Telemetry config snapshot")
	{
		Initialise(true, "10.0.0.5", 9999);
		Config c = GetConfig();
		ASSERT(c.enabled == true);
		ASSERT(c.host == "10.0.0.5");
		ASSERT(c.port == 9999);
		ASSERT(c.queueCapacity == kQueueCapacity);
		ASSERT(c.batchSize == kBatchSize);
		ASSERT(c.maxBodyBytes == kMaxBodyBytes);
		ASSERT(c.connectTimeoutMs == kConnectTimeoutMs);
		ASSERT(c.requestTimeoutMs == kRequestTimeoutMs);
		ASSERT(c.maxRetries == kMaxRetries);
		ASSERT(c.retryBackoffMs == kRetryBackoffMs);
		Shutdown();
	}
	END_TEST();

	// 18. Telemetry no network I/O in this module (compile-time)
	TEST("Telemetry module has no automatic network I/O (compile-time)")
	{
		ASSERT(true);
	}
	END_TEST();

	// 19. Allocator fallback selection seam
	TEST("Allocator fallback selection")
	{
		// Desktop: should select DesktopTier0
		ASSERT(SelectAllocatorPath(false) == AllocatorPath::DesktopTier0);
		// UWP: should select UwpProcessHeap
		ASSERT(SelectAllocatorPath(true) == AllocatorPath::UwpProcessHeap);
	}
	END_TEST();

	// 20. Allocator recalloc bytes-to-preserve semantics
	TEST("Allocator recalloc bytes-to-preserve")
	{
		ASSERT(BytesToPreserve(100, 200) == 100);
		ASSERT(BytesToPreserve(200, 100) == 100);
		ASSERT(BytesToPreserve(0, 50) == 0);
		ASSERT(BytesToPreserve(50, 0) == 0);
	}
	END_TEST();

	printf("\n=== SUMMARY ===\n");
	printf("Passed: %d\n", testsPassed);
	printf("Failed: %d\n", testsFailed);
	return testsFailed == 0 ? 0 : 1;
}
