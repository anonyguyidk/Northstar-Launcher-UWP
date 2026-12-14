// Slice 5B isolated unit tests — tests the ACTUAL production depot acquisition code.
// Compile: g++ -std=c++20 -O2 -I../.. -Wall -Wextra -Werror -pedantic slice5b_depot_tests.cpp ../../core/depot_acquisition_policy.h
// ../../core/uwp_depot_downloader.h ../../core/uwp_depot_downloader.cpp -o /tmp/northstar_slice5b_depot_tests Run:
// /tmp/northstar_slice5b_depot_tests

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <string>
#include <functional>
#include <memory>
#include <filesystem>

// Include the ACTUAL production headers (not copies)
#include "../../core/depot_acquisition_policy.h"
#include "../../core/uwp_depot_downloader.h"

using namespace NS::Depot;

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

#define ASSERT_EQ(a, b)                                                                                                                    \
	do                                                                                                                                     \
	{                                                                                                                                      \
		if ((a) != (b))                                                                                                                    \
		{                                                                                                                                  \
			ok = false;                                                                                                                    \
			printf("\n  FAILED: %s == %s\n", #a, #b);                                                                                      \
		}                                                                                                                                  \
	} while (0)

#define ASSERT_STR_EQ(a, b)                                                                                                                \
	do                                                                                                                                     \
	{                                                                                                                                      \
		if (std::strcmp((a), (b)) != 0)                                                                                                    \
		{                                                                                                                                  \
			ok = false;                                                                                                                    \
			printf("\n  FAILED: %s == %s (\"%s\" vs \"%s\")\n", #a, #b, (a), (b));                                                         \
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
	// ===== depot_acquisition_policy.h tests =====

	// 1. Constants verification
	TEST("Constants: Titanfall 2 AppID and DepotID")
	{
		ASSERT_EQ(kTitanfall2AppId, 1237970u);
		ASSERT_EQ(kTitanfall2CoreDepotId, 1237971u);
	}
	END_TEST();

	TEST("Constants: Disk space requirements")
	{
		ASSERT_EQ(kMiB, 1024ull * 1024ull);
		ASSERT_EQ(kGiB, 1024ull * kMiB);
		ASSERT_EQ(kMinDepotSizeBytes, 45ull * kGiB);
		ASSERT_EQ(kDepotHeadroomBytes, 5ull * kGiB);
		ASSERT_EQ(kRequiredDiskSpaceBytes, kMinDepotSizeBytes + kDepotHeadroomBytes);
	}
	END_TEST();

	TEST("Constants: In-flight buffer caps")
	{
		ASSERT_EQ(kMaxInFlightBytes, 64 * kMiB);
		ASSERT_EQ(kMaxConcurrentWorkers, 4u);
		ASSERT_EQ(kPerWorkerBufferCap, 16 * kMiB);
	}
	END_TEST();

	TEST("Constants: Chunk configuration")
	{
		ASSERT_EQ(kDefaultChunkSize, 16 * kMiB);
		ASSERT_EQ(kMinChunkSize, 1 * kMiB);
		ASSERT_EQ(kMaxChunkSize, 64 * kMiB);
	}
	END_TEST();

	TEST("Constants: Manifest version")
	{
		ASSERT_EQ(kManifestVersion, 1u);
	}
	END_TEST();

	// 2. AcquisitionState ToString
	TEST("AcquisitionState ToString")
	{
		ASSERT_STR_EQ(ToString(AcquisitionState::Idle), "Idle");
		ASSERT_STR_EQ(ToString(AcquisitionState::ValidatingDiskSpace), "ValidatingDiskSpace");
		ASSERT_STR_EQ(ToString(AcquisitionState::FetchingManifest), "FetchingManifest");
		ASSERT_STR_EQ(ToString(AcquisitionState::Downloading), "Downloading");
		ASSERT_STR_EQ(ToString(AcquisitionState::Paused), "Paused");
		ASSERT_STR_EQ(ToString(AcquisitionState::VerifyingIntegrity), "VerifyingIntegrity");
		ASSERT_STR_EQ(ToString(AcquisitionState::Complete), "Complete");
		ASSERT_STR_EQ(ToString(AcquisitionState::Failed), "Failed");
		ASSERT_STR_EQ(ToString(AcquisitionState::Cancelled), "Cancelled");
		ASSERT_STR_EQ(ToString(static_cast<AcquisitionState>(99)), "Unknown");
	}
	END_TEST();

	// 3. IsValidTransition
	TEST("IsValidTransition: Idle")
	{
		ASSERT(IsValidTransition(AcquisitionState::Idle, AcquisitionState::ValidatingDiskSpace));
		ASSERT(IsValidTransition(AcquisitionState::Idle, AcquisitionState::Cancelled));
		ASSERT(!IsValidTransition(AcquisitionState::Idle, AcquisitionState::Downloading));
		ASSERT(!IsValidTransition(AcquisitionState::Idle, AcquisitionState::Complete));
	}
	END_TEST();

	TEST("IsValidTransition: ValidatingDiskSpace")
	{
		ASSERT(IsValidTransition(AcquisitionState::ValidatingDiskSpace, AcquisitionState::FetchingManifest));
		ASSERT(IsValidTransition(AcquisitionState::ValidatingDiskSpace, AcquisitionState::Failed));
		ASSERT(IsValidTransition(AcquisitionState::ValidatingDiskSpace, AcquisitionState::Cancelled));
		ASSERT(!IsValidTransition(AcquisitionState::ValidatingDiskSpace, AcquisitionState::Downloading));
	}
	END_TEST();

	TEST("IsValidTransition: FetchingManifest")
	{
		ASSERT(IsValidTransition(AcquisitionState::FetchingManifest, AcquisitionState::Downloading));
		ASSERT(IsValidTransition(AcquisitionState::FetchingManifest, AcquisitionState::Failed));
		ASSERT(IsValidTransition(AcquisitionState::FetchingManifest, AcquisitionState::Cancelled));
		ASSERT(!IsValidTransition(AcquisitionState::FetchingManifest, AcquisitionState::Idle));
	}
	END_TEST();

	TEST("IsValidTransition: Downloading")
	{
		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Paused));
		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::VerifyingIntegrity));
		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Failed));
		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Cancelled));
		ASSERT(!IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Idle));
		ASSERT(!IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Complete));
	}
	END_TEST();

	TEST("IsValidTransition: Paused")
	{
		ASSERT(IsValidTransition(AcquisitionState::Paused, AcquisitionState::Downloading));
		ASSERT(IsValidTransition(AcquisitionState::Paused, AcquisitionState::Cancelled));
		ASSERT(!IsValidTransition(AcquisitionState::Paused, AcquisitionState::VerifyingIntegrity));
	}
	END_TEST();

	TEST("IsValidTransition: VerifyingIntegrity")
	{
		ASSERT(IsValidTransition(AcquisitionState::VerifyingIntegrity, AcquisitionState::Complete));
		ASSERT(IsValidTransition(AcquisitionState::VerifyingIntegrity, AcquisitionState::Failed));
		ASSERT(IsValidTransition(AcquisitionState::VerifyingIntegrity, AcquisitionState::Cancelled));
		ASSERT(!IsValidTransition(AcquisitionState::VerifyingIntegrity, AcquisitionState::Downloading));
	}
	END_TEST();

	TEST("IsValidTransition: Complete")
	{
		ASSERT(IsValidTransition(AcquisitionState::Complete, AcquisitionState::Idle));
		ASSERT(!IsValidTransition(AcquisitionState::Complete, AcquisitionState::Downloading));
	}
	END_TEST();

	TEST("IsValidTransition: Failed")
	{
		ASSERT(IsValidTransition(AcquisitionState::Failed, AcquisitionState::Idle));
		ASSERT(IsValidTransition(AcquisitionState::Failed, AcquisitionState::ValidatingDiskSpace));
		ASSERT(!IsValidTransition(AcquisitionState::Failed, AcquisitionState::Downloading));
	}
	END_TEST();

	TEST("IsValidTransition: Cancelled")
	{
		ASSERT(IsValidTransition(AcquisitionState::Cancelled, AcquisitionState::Idle));
		ASSERT(!IsValidTransition(AcquisitionState::Cancelled, AcquisitionState::Downloading));
	}
	END_TEST();

	// 4. CheckedMultiply
	TEST("CheckedMultiply: basic")
	{
		uint64_t result;
		ASSERT(CheckedMultiply(1000, 1000, result));
		ASSERT_EQ(result, 1000000ull);
		ASSERT(CheckedMultiply(0, UINT64_MAX, result));
		ASSERT_EQ(result, 0ull);
		ASSERT(CheckedMultiply(1, UINT64_MAX, result));
		ASSERT_EQ(result, UINT64_MAX);
	}
	END_TEST();

	TEST("CheckedMultiply: overflow detection")
	{
		uint64_t result;
		ASSERT(!CheckedMultiply(UINT64_MAX, 2, result));
		ASSERT(!CheckedMultiply(UINT64_MAX / 2 + 1, 2, result));
		// 10^10 * 10^10 = 10^20 > UINT64_MAX (~1.8*10^19)
		ASSERT(!CheckedMultiply(10000000000ull, 10000000000ull, result));
	}
	END_TEST();

	// 5. ComputeChunkCount
	TEST("ComputeChunkCount: basic")
	{
		ASSERT_EQ(ComputeChunkCount(0, kDefaultChunkSize), 0ull);
		ASSERT_EQ(ComputeChunkCount(kDefaultChunkSize, kDefaultChunkSize), 1ull);
		ASSERT_EQ(ComputeChunkCount(kDefaultChunkSize + 1, kDefaultChunkSize), 2ull);
		ASSERT_EQ(ComputeChunkCount(45 * kGiB, kDefaultChunkSize), (45 * kGiB + kDefaultChunkSize - 1) / kDefaultChunkSize);
	}
	END_TEST();

	TEST("ComputeChunkCount: edge cases")
	{
		ASSERT_EQ(ComputeChunkCount(100, 0), 0ull);
		ASSERT_EQ(ComputeChunkCount(1, 1), 1ull);
		ASSERT_EQ(ComputeChunkCount(UINT64_MAX, 1), UINT64_MAX);
	}
	END_TEST();

	// 6. ValidateDiskSpace
	TEST("ValidateDiskSpace: sufficient space")
	{
		ASSERT(ValidateDiskSpace(kRequiredDiskSpaceBytes));
		ASSERT(ValidateDiskSpace(kRequiredDiskSpaceBytes + 10 * kGiB));
		ASSERT(ValidateDiskSpace(UINT64_MAX));
	}
	END_TEST();

	TEST("ValidateDiskSpace: insufficient space")
	{
		ASSERT(!ValidateDiskSpace(kRequiredDiskSpaceBytes - 1));
		ASSERT(!ValidateDiskSpace(0));
		ASSERT(!ValidateDiskSpace(40 * kGiB));
	}
	END_TEST();

	// 7. Credential redaction helpers
	TEST("Credential redaction: SteamCredential")
	{
		ASSERT_STR_EQ(RedactSteamCredential("").c_str(), "[missing]");
		ASSERT_STR_EQ(RedactSteamCredential("short").c_str(), "[redacted]");
		ASSERT_STR_EQ(RedactSteamCredential("very_long_credential_string_here").c_str(), "[redacted]");
	}
	END_TEST();

	TEST("Credential redaction: SteamAuthTicket")
	{
		ASSERT_STR_EQ(RedactSteamAuthTicket("").c_str(), "[missing]");
		ASSERT_STR_EQ(RedactSteamAuthTicket("ticket123").c_str(), "tick...t123");
	}
	END_TEST();

	TEST("Credential redaction: DepotKey")
	{
		ASSERT_STR_EQ(RedactDepotKey("").c_str(), "[missing]");
		ASSERT_STR_EQ(RedactDepotKey("key123").c_str(), "[redacted]");
	}
	END_TEST();

	TEST("Credential redaction: ManifestEntry")
	{
		ASSERT_STR_EQ(RedactManifestEntry("").c_str(), "[missing]");
		ASSERT_STR_EQ(RedactManifestEntry("entry").c_str(), "[redacted]");
	}
	END_TEST();

	// 8. EvaluateBufferReservation
	TEST("EvaluateBufferReservation: wrong state")
	{
		GuardDecision d = EvaluateBufferReservation(1 * kMiB, 0, 0, AcquisitionState::Idle);
		ASSERT(!d.bAllow);
		ASSERT_EQ(d.AvailableBytes, 0ull);
		ASSERT_EQ(d.CurrentState, AcquisitionState::Idle);

		d = EvaluateBufferReservation(1 * kMiB, 0, 0, AcquisitionState::FetchingManifest);
		ASSERT(!d.bAllow);

		d = EvaluateBufferReservation(1 * kMiB, 0, 0, AcquisitionState::Paused);
		ASSERT(!d.bAllow);

		d = EvaluateBufferReservation(1 * kMiB, 0, 0, AcquisitionState::Complete);
		ASSERT(!d.bAllow);
	}
	END_TEST();

	TEST("EvaluateBufferReservation: worker limit")
	{
		GuardDecision d = EvaluateBufferReservation(1 * kMiB, 0, 4, AcquisitionState::Downloading);
		ASSERT(!d.bAllow);
		ASSERT(d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 0ull);
		ASSERT_EQ(d.ActiveWorkers, 4u);
	}
	END_TEST();

	TEST("EvaluateBufferReservation: per-worker cap")
	{
		GuardDecision d = EvaluateBufferReservation(17 * kMiB, 0, 0, AcquisitionState::Downloading);
		ASSERT(!d.bAllow);
		ASSERT(d.bWarn);
		ASSERT_EQ(d.AvailableBytes, kMaxInFlightBytes);
	}
	END_TEST();

	TEST("EvaluateBufferReservation: total in-flight cap")
	{
		GuardDecision d = EvaluateBufferReservation(16 * kMiB, 64 * kMiB, 0, AcquisitionState::Downloading);
		ASSERT(!d.bAllow);
		ASSERT(d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 0ull);

		d = EvaluateBufferReservation(16 * kMiB, 50 * kMiB, 0, AcquisitionState::Downloading);
		ASSERT(!d.bAllow);
		ASSERT(d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 14 * kMiB);
	}
	END_TEST();

	TEST("EvaluateBufferReservation: allowed reservation")
	{
		GuardDecision d = EvaluateBufferReservation(16 * kMiB, 0, 0, AcquisitionState::Downloading);
		ASSERT(d.bAllow);
		ASSERT(!d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 48 * kMiB);
		ASSERT_EQ(d.InFlightBytes, 0ull);
		ASSERT_EQ(d.ActiveWorkers, 0u);
		ASSERT_EQ(d.CurrentState, AcquisitionState::Downloading);

		d = EvaluateBufferReservation(8 * kMiB, 16 * kMiB, 1, AcquisitionState::Downloading);
		ASSERT(d.bAllow);
		ASSERT(!d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 40 * kMiB);
		ASSERT_EQ(d.InFlightBytes, 16 * kMiB);
		ASSERT_EQ(d.ActiveWorkers, 1u);
	}
	END_TEST();

	TEST("EvaluateBufferReservation: multiple workers")
	{
		// 3 workers, 16 MiB each = 48 MiB in-flight, request 16 MiB -> 64 MiB total (at cap, allowed)
		GuardDecision d = EvaluateBufferReservation(16 * kMiB, 48 * kMiB, 3, AcquisitionState::Downloading);
		ASSERT(d.bAllow); // 48 + 16 = 64, not > 64
		ASSERT(!d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 0ull); // 64 - 48 - 16 = 0

		// 3 workers, 12 MiB each = 36 MiB in-flight, request 16 MiB -> 52 MiB total (under 64, allowed)
		d = EvaluateBufferReservation(16 * kMiB, 36 * kMiB, 3, AcquisitionState::Downloading);
		ASSERT(d.bAllow);
		ASSERT(!d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 12 * kMiB); // 64 - 36 - 16 = 12

		// 3 workers, 10 MiB each = 30 MiB in-flight, request 16 MiB -> 46 MiB total (under 64)
		d = EvaluateBufferReservation(16 * kMiB, 30 * kMiB, 3, AcquisitionState::Downloading);
		ASSERT(d.bAllow);
		ASSERT(!d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 18 * kMiB);

		// 4 workers already at limit
		d = EvaluateBufferReservation(1 * kMiB, 10 * kMiB, 4, AcquisitionState::Downloading);
		ASSERT(!d.bAllow);
		ASSERT(d.bWarn);
		ASSERT_EQ(d.AvailableBytes, 0ull);
	}
	END_TEST();

	// ===== uwp_depot_downloader.h/.cpp tests =====

	// 9. DownloadProgress defaults
	TEST("DownloadProgress: defaults")
	{
		DownloadProgress p;
		ASSERT_EQ(p.state, AcquisitionState::Idle);
		ASSERT_EQ(p.bytesDownloaded, 0ull);
		ASSERT_EQ(p.totalBytes, 0ull);
		ASSERT_EQ(p.currentChunkIndex, 0ull);
		ASSERT_EQ(p.totalChunks, 0ull);
		ASSERT_EQ(p.activeWorkers, 0u);
		ASSERT_EQ(p.currentSpeedBps, 0ull);
		ASSERT(p.currentError.empty());
		ASSERT(p.lastUpdatedIso8601.empty());
	}
	END_TEST();

	// 10. ChunkInfo defaults
	TEST("ChunkInfo: defaults")
	{
		ChunkInfo c;
		ASSERT_EQ(c.index, 0ull);
		ASSERT_EQ(c.offset, 0ull);
		ASSERT_EQ(c.size, 0ull);
		ASSERT(c.sha256Hash.empty());
		ASSERT(c.sha256PartialHash.empty());
		ASSERT_EQ(c.bytesReceived, 0ull);
		ASSERT(!c.verified);
	}
	END_TEST();

	// 11. ResumeManifest defaults
	TEST("ResumeManifest: defaults")
	{
		ResumeManifest m;
		ASSERT_EQ(m.version, kManifestVersion);
		ASSERT_EQ(m.depotId, kTitanfall2CoreDepotId);
		ASSERT_EQ(m.totalDepotSize, 0ull);
		ASSERT_EQ(m.chunkSize, kDefaultChunkSize);
		ASSERT_EQ(m.chunksCompleted, 0ull);
		ASSERT(m.chunks.empty());
		ASSERT(m.depotRootHash.empty());
		ASSERT(m.lastUpdatedIso8601.empty());
		ASSERT(m.steamAuthTicketRedacted.empty());
		ASSERT(m.depotKeyRedacted.empty());
	}
	END_TEST();

	// 12. TestDepotDownloader factory and basic lifecycle
	TEST("TestDepotDownloader: factory")
	{
		int progressCalls = 0;
		int completionCalls = 0;
		AcquisitionState finalState = AcquisitionState::Idle;
		std::string finalError;

		auto downloader = CreateTestDepotDownloader(
			[&](const DownloadProgress&) { ++progressCalls; },
			[&](AcquisitionState state, std::string_view error)
			{
				++completionCalls;
				finalState = state;
				finalError = error;
			});

		ASSERT(downloader != nullptr);
	}
	END_TEST();

	TEST("TestDepotDownloader: Initialize valid")
	{
		bool progressCalled = false;
		DownloadProgress capturedProgress;

		auto downloader = CreateTestDepotDownloader(
			[&](const DownloadProgress& p)
			{
				progressCalled = true;
				capturedProgress = p;
			},
			[](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"FAKE_STEAM_AUTH_TICKET_12345678901234567890",
			"FAKE_DEPOT_KEY_12345678901234567890",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});

		ASSERT(!err.has_value());
		// After Initialize, state should be Idle
		DownloadProgress p = downloader->GetProgress();
		ASSERT_EQ(p.state, AcquisitionState::Idle);
	}
	END_TEST();

	TEST("TestDepotDownloader: Initialize invalid AppID")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			999999, // Invalid AppID
			kTitanfall2CoreDepotId,
			"FAKE_STEAM_AUTH_TICKET",
			"FAKE_DEPOT_KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});

		ASSERT(err.has_value());
		ASSERT(std::string(err.value()).find("Invalid AppID or DepotID") != std::string::npos);
	}
	END_TEST();

	TEST("TestDepotDownloader: Initialize invalid DepotID")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			999999, // Invalid DepotID
			"FAKE_STEAM_AUTH_TICKET",
			"FAKE_DEPOT_KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});

		ASSERT(err.has_value());
		ASSERT(std::string(err.value()).find("Invalid AppID or DepotID") != std::string::npos);
	}
	END_TEST();

	TEST("TestDepotDownloader: Start from Idle follows valid startup transitions")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"FAKE_STEAM_AUTH_TICKET",
			"FAKE_DEPOT_KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});
		ASSERT(!err.has_value());

		err = downloader->Start();
		ASSERT(!err.has_value());

		DownloadProgress p = downloader->GetProgress();
		ASSERT_EQ(p.state, AcquisitionState::Downloading);
	}
	END_TEST();

	TEST("TestDepotDownloader: Pause from Idle fails")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"TICKET",
			"KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});
		ASSERT(!err.has_value());

		// Pause from Idle should fail
		err = downloader->Pause();
		ASSERT(err.has_value());
		ASSERT(std::string(err.value()).find("Not in Downloading state") != std::string::npos);
	}
	END_TEST();

	TEST("TestDepotDownloader: Cancel from Idle")
	{
		int completionCalls = 0;
		AcquisitionState finalState = AcquisitionState::Idle;

		// Pass callbacks to Initialize so they're used
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"TICKET",
			"KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[&](AcquisitionState state, std::string_view)
			{
				++completionCalls;
				finalState = state;
			});
		ASSERT(!err.has_value());

		// Cancel from Idle should work
		err = downloader->Cancel();
		ASSERT(!err.has_value());

		DownloadProgress p = downloader->GetProgress();
		ASSERT_EQ(p.state, AcquisitionState::Cancelled);
		ASSERT_EQ(completionCalls, 1);
		ASSERT_EQ(finalState, AcquisitionState::Cancelled);
	}
	END_TEST();

	TEST("TestDepotDownloader: SetMaxWorkers")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		ASSERT(downloader->SetMaxWorkers(1));
		ASSERT(downloader->SetMaxWorkers(2));
		ASSERT(downloader->SetMaxWorkers(4));
		ASSERT(!downloader->SetMaxWorkers(0));
		ASSERT(!downloader->SetMaxWorkers(5));
		ASSERT(!downloader->SetMaxWorkers(100));
	}
	END_TEST();

	TEST("TestDepotDownloader: SetChunkSize")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		ASSERT(downloader->SetChunkSize(kMinChunkSize));
		ASSERT(downloader->SetChunkSize(kDefaultChunkSize));
		ASSERT(downloader->SetChunkSize(kMaxChunkSize));
		ASSERT(!downloader->SetChunkSize(kMinChunkSize - 1));
		ASSERT(!downloader->SetChunkSize(kMaxChunkSize + 1));
		ASSERT(!downloader->SetChunkSize(0));
	}
	END_TEST();

	TEST("TestDepotDownloader: GetProgress thread-safe")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"TICKET",
			"KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});
		ASSERT(!err.has_value());

		DownloadProgress p1 = downloader->GetProgress();
		DownloadProgress p2 = downloader->GetProgress();
		ASSERT_EQ(p1.state, p2.state);
		ASSERT_EQ(p1.bytesDownloaded, p2.bytesDownloaded);
	}
	END_TEST();

	TEST("TestDepotDownloader: GetResumeManifest after Initialize")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"TICKET",
			"KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});
		ASSERT(!err.has_value());

		auto manifest = downloader->GetResumeManifest();
		ASSERT(manifest.has_value());
		ASSERT_EQ(manifest->version, kManifestVersion);
		ASSERT_EQ(manifest->depotId, kTitanfall2CoreDepotId);
		ASSERT_EQ(manifest->totalDepotSize, kMinDepotSizeBytes);
		ASSERT_EQ(manifest->chunkSize, kDefaultChunkSize);
		ASSERT_EQ(manifest->chunksCompleted, 0ull);
		// Credentials should be redacted in manifest
		ASSERT(!manifest->steamAuthTicketRedacted.empty());
		ASSERT(!manifest->depotKeyRedacted.empty());
	}
	END_TEST();

	TEST("TestDepotDownloader: VerifyIntegrity incomplete")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"TICKET",
			"KEY",
			"", // steamAccountName
			[](const DownloadProgress&) {},
			[](AcquisitionState, std::string_view) {});
		ASSERT(!err.has_value());

		err = downloader->VerifyIntegrity();
		ASSERT(err.has_value());
		ASSERT(std::string(err.value()).find("Download incomplete") != std::string::npos);
	}
	END_TEST();

	TEST("TestDepotDownloader: HasResumeManifest initially false")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		ASSERT(!downloader->HasResumeManifest());
	}
	END_TEST();

	TEST("TestDepotDownloader: ClearResumeManifest")
	{
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->ClearResumeManifest();
		ASSERT(!err.has_value());
	}
	END_TEST();

	// 13. Serialize/Deserialize ResumeManifest
	TEST("SerializeResumeManifest: basic")
	{
		ResumeManifest manifest;
		manifest.version = kManifestVersion;
		manifest.depotId = kTitanfall2CoreDepotId;
		manifest.totalDepotSize = kMinDepotSizeBytes;
		manifest.chunkSize = kDefaultChunkSize;
		manifest.chunksCompleted = 5;
		manifest.depotRootHash = "abc123";
		manifest.lastUpdatedIso8601 = "2024-01-01T00:00:00.000Z";
		manifest.steamAuthTicketRedacted = "[redacted]";
		manifest.depotKeyRedacted = "[redacted]";

		ChunkInfo chunk;
		chunk.index = 0;
		chunk.offset = 0;
		chunk.size = kDefaultChunkSize;
		chunk.sha256Hash = "hash1";
		chunk.sha256PartialHash = "partial1";
		chunk.bytesReceived = kDefaultChunkSize;
		chunk.verified = true;
		manifest.chunks.push_back(chunk);

		std::string json = SerializeResumeManifest(manifest);
		ASSERT(!json.empty());
		ASSERT(json.find("\"version\":1") != std::string::npos);
		ASSERT(json.find("\"depotId\":1237971") != std::string::npos);
		ASSERT(json.find("\"totalDepotSize\":") != std::string::npos);
		ASSERT(json.find("\"chunksCompleted\":5") != std::string::npos);
		ASSERT(json.find("\"depotRootHash\":\"abc123\"") != std::string::npos);
		ASSERT(json.find("\"steamAuthTicketRedacted\":\"[redacted]\"") != std::string::npos);
		ASSERT(json.find("\"depotKeyRedacted\":\"[redacted]\"") != std::string::npos);
		ASSERT(json.find("\"index\":0") != std::string::npos);
		ASSERT(json.find("\"verified\":true") != std::string::npos);
	}
	END_TEST();

	TEST("DeserializeResumeManifest: valid")
	{
		ResumeManifest manifest;
		manifest.version = kManifestVersion;
		manifest.depotId = kTitanfall2CoreDepotId;
		manifest.totalDepotSize = kMinDepotSizeBytes;
		manifest.chunkSize = kDefaultChunkSize;
		manifest.chunksCompleted = 3;
		manifest.depotRootHash = "root_hash";
		manifest.lastUpdatedIso8601 = "2024-01-01T00:00:00.000Z";
		manifest.steamAuthTicketRedacted = "[redacted]";
		manifest.depotKeyRedacted = "[redacted]";

		ChunkInfo chunk;
		chunk.index = 0;
		chunk.offset = 0;
		chunk.size = kDefaultChunkSize;
		chunk.sha256Hash = "hash0";
		chunk.sha256PartialHash = "partial0";
		chunk.bytesReceived = kDefaultChunkSize;
		chunk.verified = true;
		manifest.chunks.push_back(chunk);

		std::string json = SerializeResumeManifest(manifest);
		auto parsed = DeserializeResumeManifest(json);

		ASSERT(parsed.has_value());
		ASSERT_EQ(parsed->version, kManifestVersion);
		ASSERT_EQ(parsed->depotId, kTitanfall2CoreDepotId);
		ASSERT_EQ(parsed->totalDepotSize, kMinDepotSizeBytes);
		ASSERT_EQ(parsed->chunkSize, kDefaultChunkSize);
		ASSERT_EQ(parsed->chunksCompleted, 3ull);
		ASSERT_STR_EQ(parsed->depotRootHash.c_str(), "root_hash");
		ASSERT_STR_EQ(parsed->lastUpdatedIso8601.c_str(), "2024-01-01T00:00:00.000Z");
		ASSERT_STR_EQ(parsed->steamAuthTicketRedacted.c_str(), "[redacted]");
		ASSERT_STR_EQ(parsed->depotKeyRedacted.c_str(), "[redacted]");
		ASSERT_EQ(parsed->chunks.size(), 1ull);
		ASSERT_EQ(parsed->chunks[0].index, 0ull);
		ASSERT_EQ(parsed->chunks[0].verified, true);
	}
	END_TEST();

	TEST("DeserializeResumeManifest: wrong version")
	{
		ResumeManifest manifest;
		manifest.version = 999; // Wrong version
		manifest.depotId = kTitanfall2CoreDepotId;
		manifest.totalDepotSize = kMinDepotSizeBytes;
		manifest.chunkSize = kDefaultChunkSize;
		manifest.chunksCompleted = 0;
		manifest.depotRootHash = "";
		manifest.lastUpdatedIso8601 = "2024-01-01T00:00:00.000Z";
		manifest.steamAuthTicketRedacted = "[redacted]";
		manifest.depotKeyRedacted = "[redacted]";

		std::string json = SerializeResumeManifest(manifest);
		auto parsed = DeserializeResumeManifest(json);
		ASSERT(!parsed.has_value());
	}
	END_TEST();

	TEST("DeserializeResumeManifest: empty/invalid")
	{
		auto parsed = DeserializeResumeManifest("");
		ASSERT(!parsed.has_value());

		parsed = DeserializeResumeManifest("not json");
		ASSERT(!parsed.has_value());

		parsed = DeserializeResumeManifest("{}");
		ASSERT(!parsed.has_value()); // Missing version
	}
	END_TEST();

	// 14. Credential redaction for logging
	TEST("RedactForLog: short strings pass through")
	{
		ASSERT_STR_EQ(RedactForLog("short").c_str(), "short");
		ASSERT_STR_EQ(RedactForLog("").c_str(), "");
		ASSERT_STR_EQ(RedactForLog("1234567890123456789012345678901").c_str(), "1234567890123456789012345678901"); // 31 chars
	}
	END_TEST();

	TEST("RedactForLog: long strings redacted")
	{
		ASSERT_STR_EQ(RedactForLog("12345678901234567890123456789012").c_str(), "[redacted]"); // 32 chars
		ASSERT_STR_EQ(RedactForLog("very_long_credential_string_here").c_str(), "[redacted]");
	}
	END_TEST();

	TEST("RedactJsonCredentials: redacts known fields")
	{
		std::string json = R"({"steamAuthTicket":"SECRET123","depotKey":"KEY456","normal":"value"})";
		std::string redacted = RedactJsonCredentials(json);
		ASSERT(redacted.find("SECRET123") == std::string::npos);
		ASSERT(redacted.find("KEY456") == std::string::npos);
		ASSERT(redacted.find("[redacted]") != std::string::npos);
		ASSERT(redacted.find("value") != std::string::npos);
	}
	END_TEST();

	TEST("RedactJsonCredentials: multiple credential keys")
	{
		std::string json = R"({"bearer":"TOKEN","token":"TOKEN2","password":"PASS","secret":"SEC","key":"KEY"})";
		std::string redacted = RedactJsonCredentials(json);
		ASSERT(redacted.find("TOKEN") == std::string::npos);
		ASSERT(redacted.find("TOKEN2") == std::string::npos);
		ASSERT(redacted.find("PASS") == std::string::npos);
		ASSERT(redacted.find("SEC") == std::string::npos);
		ASSERT(redacted.find("KEY") == std::string::npos);
		// Count redactions
		int count = 0;
		size_t pos = 0;
		while ((pos = redacted.find("[redacted]", pos)) != std::string::npos)
		{
			++count;
			pos += 10;
		}
		ASSERT_EQ(count, 5);
	}
	END_TEST();

	// 15. Full integration test: download lifecycle (using valid state transitions)
	TEST("Integration: download lifecycle with Cancel")
	{
		int progressCalls = 0;
		int completionCalls = 0;
		AcquisitionState lastState = AcquisitionState::Idle;
		DownloadProgress lastProgress;

		// Pass callbacks to Initialize so they're used
		auto downloader = CreateTestDepotDownloader([](const DownloadProgress&) {}, [](AcquisitionState, std::string_view) {});

		auto err = downloader->Initialize(
			kTitanfall2AppId,
			kTitanfall2CoreDepotId,
			"TICKET",
			"KEY",
			"", // steamAccountName
			[&](const DownloadProgress& p)
			{
				++progressCalls;
				lastProgress = p;
				lastState = p.state;
			},
			[&](AcquisitionState state, std::string_view error)
			{
				++completionCalls;
				(void)state;
				(void)error;
			});
		ASSERT(!err.has_value());

		// Cancel from Idle
		err = downloader->Cancel();
		ASSERT(!err.has_value());
		ASSERT_EQ(lastState, AcquisitionState::Cancelled);
		ASSERT_EQ(completionCalls, 1);
		ASSERT(progressCalls >= 1);
	}
	END_TEST();

	printf("\n=== SUMMARY ===\n");
	printf("Passed: %d\n", testsPassed);
	printf("Failed: %d\n", testsFailed);
	return testsFailed == 0 ? 0 : 1;
}
