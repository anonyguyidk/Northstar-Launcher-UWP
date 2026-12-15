#include "../../host/uwp/UwpRuntimePolicy.h"
#include "../../host/uwp/UwpDiagnosticBufferPolicy.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace northstar::uwp;

namespace
{
	int passed = 0;
	int failed = 0;
	GameFolderPreflightInput ValidInput()
	{
		return {
			"D:\\DevelopmentFiles",
			"D:\\DevelopmentFiles\\Northstar\\Titanfall2",
			"S:\\Package\\NorthstarDLL.dll",
			true,
			true,
			true,
			true,
			true,
			true};
	}
} // namespace

#define TEST(name)                                                                                                                         \
	do                                                                                                                                     \
	{                                                                                                                                      \
		std::printf("TEST: %s ... ", name);                                                                                                \
		std::fflush(stdout);                                                                                                               \
		bool ok = true;
#define ASSERT(expr)                                                                                                                       \
	do                                                                                                                                     \
	{                                                                                                                                      \
		if (!(expr))                                                                                                                       \
		{                                                                                                                                  \
			ok = false;                                                                                                                    \
			std::printf("\n  FAILED: %s\n", #expr);                                                                                        \
		}                                                                                                                                  \
	} while (0)
#define END_TEST()                                                                                                                         \
	if (ok)                                                                                                                                \
	{                                                                                                                                      \
		++passed;                                                                                                                          \
		std::printf("OK\n");                                                                                                               \
	}                                                                                                                                      \
	else                                                                                                                                   \
	{                                                                                                                                      \
		++failed;                                                                                                                          \
	}                                                                                                                                      \
	}                                                                                                                                      \
	while (0)

int main()
{
	TEST("load preflight accepts valid external folder and packaged DLL")
	{
		const auto result = EvaluateLoadPreflight(ValidInput());
		ASSERT(result.ready);
	}
	END_TEST();

	TEST("load preflight rejects missing unavailable or escaping game folders")
	{
		auto input = ValidInput();
		input.storagePath = "relative";
		ASSERT(!EvaluateLoadPreflight(input).ready);
		input = ValidInput();
		input.storageExists = false;
		ASSERT(!EvaluateLoadPreflight(input).ready);
		input = ValidInput();
		input.depotTarget = "E:\\Other";
		ASSERT(!EvaluateLoadPreflight(input).ready);
	}
	END_TEST();

	TEST("load preflight rejects missing depot or Northstar DLL")
	{
		auto input = ValidInput();
		input.depotIsDirectory = false;
		ASSERT(!EvaluateLoadPreflight(input).ready);
		input = ValidInput();
		input.packagedNorthstarExists = false;
		ASSERT(!EvaluateLoadPreflight(input).ready);
	}
	END_TEST();

	TEST("launch preflight additionally requires Titanfall2 executable")
	{
		auto input = ValidInput();
		input.gameExecutableExists = false;
		ASSERT(EvaluateLoadPreflight(input).ready);
		ASSERT(!EvaluateLaunchPreflight(input).ready);
		input.gameExecutableExists = true;
		ASSERT(EvaluateLaunchPreflight(input).ready);
	}
	END_TEST();

	TEST("memory safe abort covers query failure hard stop emergency and denied work")
	{
		NS::MemoryGuard::GuardDecision decision;
		decision.bAllow = true;
		decision.Level = NS::MemoryGuard::PressureLevel::Normal;
		ASSERT(!ShouldSafeAbortRuntime(decision));
		decision.bFailClosed = true;
		ASSERT(ShouldSafeAbortRuntime(decision));
		decision = {};
		decision.bAllow = true;
		decision.bHardStop = true;
		decision.Level = NS::MemoryGuard::PressureLevel::Normal;
		ASSERT(ShouldSafeAbortRuntime(decision));
		decision = {};
		decision.bAllow = true;
		decision.Level = NS::MemoryGuard::PressureLevel::Emergency;
		ASSERT(ShouldSafeAbortRuntime(decision));
		decision = {};
		decision.Level = NS::MemoryGuard::PressureLevel::Normal;
		ASSERT(ShouldSafeAbortRuntime(decision));
	}
	END_TEST();

	TEST("diagnostic redaction removes EA Steam PIN and control characters")
	{
		const std::string redacted = RedactDiagnosticText("pin=123456 token=QV0SECRET ticket=eyJSTEAM\nnext");
		ASSERT(redacted.find("123456") == std::string::npos);
		ASSERT(redacted.find("QV0SECRET") == std::string::npos);
		ASSERT(redacted.find("eyJSTEAM") == std::string::npos);
		ASSERT(redacted.find('\n') == std::string::npos);
		ASSERT(redacted.find("[redacted]") != std::string::npos);
	}
	END_TEST();

	TEST("breadcrumb append flushes and closes before returning")
	{
		const auto path = std::filesystem::temp_directory_path() /
						  ("northstar-breadcrumb-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".log");
		ASSERT(AppendFlushedBreadcrumb(path, "before LoadLibraryW pin=123456"));
		std::ifstream input(path);
		const std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
		ASSERT(contents.find("before LoadLibraryW") != std::string::npos);
		ASSERT(contents.find("123456") == std::string::npos);
		ASSERT(!contents.empty() && contents.back() == '\n');
		input.close();
		std::filesystem::remove(path);
	}
	END_TEST();

	TEST("entry log starts fresh and preserves same-version history")
	{
		const auto root = std::filesystem::temp_directory_path() /
			("northstar-log-new-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		const auto path = root / "NorthstarUwpHost-entry.log";
		ASSERT(PrepareVersionedEntryLog(path, "0.0.228.0", "20261215T090000Z", "100"));
		ASSERT(AppendFlushedBreadcrumb(path, "first milestone"));
		ASSERT(PrepareVersionedEntryLog(path, "0.0.228.0", "20261215T090100Z", "100"));
		ASSERT(AppendFlushedBreadcrumb(path, "second milestone"));
		ASSERT(!std::filesystem::exists(root / "old_logs"));
		std::ifstream input(path);
		const std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
		input.close();
		ASSERT(contents.find(EntryLogVersionHeader("0.0.228.0")) == 0);
		ASSERT(contents.find("first milestone") != std::string::npos);
		ASSERT(contents.find("second milestone") != std::string::npos);
		std::filesystem::remove_all(root);
	}
	END_TEST();

	TEST("entry log upgrade archives previous package into old_logs")
	{
		const auto root = std::filesystem::temp_directory_path() /
			("northstar-log-upgrade-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		const auto path = root / "NorthstarUwpHost-entry.log";
		ASSERT(PrepareVersionedEntryLog(path, "0.0.227.0", "20261215T085000Z", "100"));
		ASSERT(AppendFlushedBreadcrumb(path, "old package milestone"));
		ASSERT(PrepareVersionedEntryLog(path, "0.0.228.0", "20261215T090000Z", "101"));
		const auto archive = root / "old_logs" / "NorthstarUwpHost-entry-0.0.227.0-20261215T090000Z-101.log";
		ASSERT(std::filesystem::exists(archive));
		std::ifstream oldInput(archive);
		const std::string oldContents((std::istreambuf_iterator<char>(oldInput)), std::istreambuf_iterator<char>());
		oldInput.close();
		ASSERT(oldContents.find("old package milestone") != std::string::npos);
		std::ifstream newInput(path);
		const std::string newContents((std::istreambuf_iterator<char>(newInput)), std::istreambuf_iterator<char>());
		newInput.close();
		ASSERT(newContents == EntryLogVersionHeader("0.0.228.0") + "\n");
		std::filesystem::remove_all(root);
	}
	END_TEST();

	TEST("entry log treats unversioned log as legacy and archives it")
	{
		const auto root = std::filesystem::temp_directory_path() /
			("northstar-log-legacy-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(root);
		const auto path = root / "NorthstarUwpHost-entry.log";
		ASSERT(AppendFlushedBreadcrumb(path, "[2026-12-14T00:00:00Z] legacy milestone"));
		ASSERT(PrepareVersionedEntryLog(path, "0.0.228.0", "20261215T090000Z", "102"));
		const auto archive = root / "old_logs" / "NorthstarUwpHost-entry-legacy-20261215T090000Z-102.log";
		ASSERT(std::filesystem::exists(archive));
		ASSERT(EntryLogPackageVersion("not a version header") == "");
		ASSERT(EntryLogPackageVersion(EntryLogVersionHeader("0.0.228.0")) == "0.0.228.0");
		std::filesystem::remove_all(root);
	}
	END_TEST();

	TEST("memory guard preserves five GiB ceiling and safe-abort threshold")
	{
		using namespace NS::MemoryGuard;
		ASSERT(ComputeEffectiveCeiling(12 * kGiB) == 5 * kGiB);
		const auto allowed = EvaluateGuard(true, 4 * kGiB, 5 * kGiB, 0, PressureLevel::Normal);
		ASSERT(allowed.bAllow);
		ASSERT(!ShouldSafeAbortRuntime(allowed));
		const auto stopped = EvaluateGuard(true, 47ULL * kGiB / 10ULL, 5 * kGiB, 0, PressureLevel::Normal);
		ASSERT(stopped.bHardStop);
		ASSERT(ShouldSafeAbortRuntime(stopped));
	}
	END_TEST();

	std::printf("\n=== SUMMARY ===\nPassed: %d\nFailed: %d\n", passed, failed);
	return failed == 0 ? 0 : 1;
}
