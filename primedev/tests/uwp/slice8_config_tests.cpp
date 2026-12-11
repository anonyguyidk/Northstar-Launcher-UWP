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

	TEST("Steam ticket is required and depot key is optional")
	{
		ASSERT(ClassifySteamCredentials({}) == SteamReadiness::Missing);
		ASSERT(ClassifySteamCredentials({"", "OPTIONAL_KEY"}) == SteamReadiness::Invalid);
		ASSERT(ClassifySteamCredentials({"TICKET", ""}) == SteamReadiness::Ready);
		ASSERT(ClassifySteamCredentials({"TICKET", "KEY"}) == SteamReadiness::Ready);
		ASSERT(ClassifySteamCredentials({"BAD TICKET", ""}) == SteamReadiness::Invalid);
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
		ASSERT(NS::Depot::RedactSteamAuthTicket("STEAM_SECRET") == "[redacted]");
		ASSERT(NS::Depot::RedactDepotKey("DEPOT_SECRET") == "[redacted]");
	}
	END_TEST();

	std::printf("\n=== SUMMARY ===\nPassed: %d\nFailed: %d\n", passed, failed);
	return failed == 0 ? 0 : 1;
}
