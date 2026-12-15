#include "../../host/uwp/UwpLauncherConfig.h"

#include <cstdio>
#include <string>

using namespace northstar::uwp;

namespace
{
	int passed = 0;
	int failed = 0;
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
	TEST("EA redaction never exposes credential material")
	{
		Credential credential;
		credential.remid = "SECRET_REMID_123";
		credential.sid = "SECRET_SID_123";
		credential.bearer_token = "SECRET_BEARER_123";
		const std::string masked = redact_credential(credential);
		ASSERT(masked.find("SECRET") == std::string::npos);
		ASSERT(masked.find("[redacted]") != std::string::npos);
	}
	END_TEST();

	TEST("Steam ticket and account name are required and depot key is optional")
	{
		ASSERT(ClassifySteamCredentials({}) == SteamReadiness::Missing);
		ASSERT(ClassifySteamCredentials({"", "OPTIONAL_KEY", "account"}) == SteamReadiness::Invalid);
		ASSERT(ClassifySteamCredentials({"TICKET", "", ""}) == SteamReadiness::Invalid);
		ASSERT(ClassifySteamCredentials({"TICKET", "", "account"}) == SteamReadiness::Ready);
		ASSERT(ClassifySteamCredentials({"TICKET", "KEY", "account"}) == SteamReadiness::Ready);
		ASSERT(ClassifySteamCredentials({"BAD TICKET", "", "account"}) == SteamReadiness::Invalid);
	}
	END_TEST();

	TEST("external Windows paths are accepted without LocalState targets")
	{
		ASSERT(IsExternalStorageSelection("D:\\DevelopmentFiles", "Q:\\LocalState"));
		ASSERT(IsExternalStorageSelection("E:\\Games", "Q:\\LocalState"));
		ASSERT(!IsExternalStorageSelection("Q:\\LocalState\\Depot", "Q:\\LocalState"));
		ASSERT(!IsExternalStorageSelection("relative\\Depot", "Q:\\LocalState"));
		ASSERT(!IsExternalStorageSelection("E:\\Games\\..\\Secrets", "Q:\\LocalState"));
	}
	END_TEST();

	TEST("path containment handles roots separators and case")
	{
		ASSERT(WindowsPathEqualOrChild("e:\\GAMES\\Titanfall2", "E:\\Games"));
		ASSERT(WindowsPathEqualOrChild("E:/Games", "e:\\"));
		ASSERT(!WindowsPathEqualOrChild("E:\\Games2", "E:\\Games"));
	}
	END_TEST();

	TEST("depot target stays on selected external storage")
	{
		ASSERT(DepotTargetFor("E:\\Games") == "E:\\Games\\Northstar\\Titanfall2");
		ASSERT(DepotTargetFor("E:\\") == "E:\\Northstar\\Titanfall2");
		ASSERT(DepotTargetFor("relative").empty());
	}
	END_TEST();

	TEST("storage selection round trip preserves path grant and source")
	{
		StorageSelection input {"D:\\DevelopmentFiles\\Games", "FAKE_ACCESS_GRANT", "picker"};
		const auto output = ParseStorageSelection(SerializeStorageSelection(input));
		ASSERT(output.has_value());
		ASSERT(output->path == input.path);
		ASSERT(output->accessToken == input.accessToken);
		ASSERT(output->source == input.source);
	}
	END_TEST();

	TEST("malformed storage selection is rejected")
	{
		ASSERT(!ParseStorageSelection("path=E:\\Games\n").has_value());
		ASSERT(!ParseStorageSelection("version=1\npath=relative\n").has_value());
		ASSERT(!ParseStorageSelection({}).has_value());
	}
	END_TEST();

	TEST("depot AppID and redaction constants remain intact")
	{
		ASSERT(NS::Depot::kTitanfall2AppId == 1237970u);
		ASSERT(NS::Depot::RedactSteamAuthTicket("STEAM_SECRET") == "STEA...CRET");
		ASSERT(NS::Depot::RedactDepotKey("DEPOT_SECRET") == "DEPO...CRET");
	}
	END_TEST();

	TEST("diagnostics defaults to LocalState and external selection round trips")
	{
		DiagnosticsSelection local;
		ASSERT(local.kind == DiagnosticsDestinationKind::LocalState);
		ASSERT(ParseDiagnosticsSelection(SerializeDiagnosticsSelection(local))->kind == DiagnosticsDestinationKind::LocalState);
		DiagnosticsSelection external {DiagnosticsDestinationKind::External, "D:\\DevelopmentFiles", "DIAG_GRANT", "picker"};
		const auto parsed = ParseDiagnosticsSelection(SerializeDiagnosticsSelection(external));
		ASSERT(parsed.has_value());
		ASSERT(parsed->kind == DiagnosticsDestinationKind::External);
		ASSERT(parsed->path == external.path);
		ASSERT(parsed->accessToken == external.accessToken);
	}
	END_TEST();

	TEST("diagnostics parser rejects malformed destinations and unsafe paths")
	{
		ASSERT(!ParseDiagnosticsSelection("version=1\ndestination=network\n").has_value());
		ASSERT(!ParseDiagnosticsSelection("version=1\ndestination=external\npath=relative\n").has_value());
		ASSERT(!ParseDiagnosticsSelection("destination=local\n").has_value());
	}
	END_TEST();

	TEST("diagnostics target uses writable external folder")
	{
		DiagnosticsSelection external {DiagnosticsDestinationKind::External, "D:\\DevelopmentFiles", {}, "development-files"};
		const auto result = ResolveDiagnosticsTarget(external, "Q:\\LocalState", true, true);
		ASSERT(result.requestedExternal);
		ASSERT(result.usingExternal);
		ASSERT(!result.fellBack);
		ASSERT(result.activePath == "D:\\DevelopmentFiles");
	}
	END_TEST();

	TEST("diagnostics target falls back when external is missing or not writable")
	{
		DiagnosticsSelection external {DiagnosticsDestinationKind::External, "D:\\DevelopmentFiles", {}, "development-files"};
		for (const auto& availability : {std::pair<bool, bool> {false, true}, {true, false}, {false, false}})
		{
			const auto result = ResolveDiagnosticsTarget(external, "Q:\\LocalState", availability.first, availability.second);
			ASSERT(!result.usingExternal);
			ASSERT(result.fellBack);
			ASSERT(result.activePath == "Q:\\LocalState");
		}
	}
	END_TEST();

	TEST("LocalState diagnostics never require an external availability check")
	{
		const auto result = ResolveDiagnosticsTarget({}, "Q:\\LocalState", false, false);
		ASSERT(!result.requestedExternal);
		ASSERT(!result.usingExternal);
		ASSERT(!result.fellBack);
		ASSERT(result.activePath == "Q:\\LocalState");
	}
	END_TEST();

	std::printf("\n=== SUMMARY ===\nPassed: %d\nFailed: %d\n", passed, failed);
	return failed == 0 ? 0 : 1;
}
