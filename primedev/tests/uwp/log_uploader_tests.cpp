#include "../../host/uwp/LogUploadPolicy.h"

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
	TEST("default settings serialize with the exact blank schema")
	{
		LogUploadSettings settings;
		ASSERT(settings.webhookUrl.empty());
		ASSERT(settings.agentId.empty());
		ASSERT(settings.bearerToken.empty());
		ASSERT(SerializeLogWebhookSettings(settings) == "url=\nagentId=\n");
	}
	END_TEST();

	TEST("placeholders and missing token defer remote upload")
	{
		LogUploadSettings settings;
		ASSERT(!IsLogUploadConfigured(settings));
		settings.bearerToken = "configured-secret";
		ASSERT(!IsLogUploadConfigured(settings));
		ASSERT(!IsValidHttpsWebhookUrl("http://100.76.23.51:8472/"));
		ASSERT(!IsValidHttpsWebhookUrl("https://<YOUR-PUBLIC-HOST>/hooks/agent"));
	}
	END_TEST();

	TEST("public HTTPS URL and token enable upload")
	{
		LogUploadSettings settings;
		settings.webhookUrl = "https://hooks.example.com/hooks/agent";
		settings.bearerToken = "configured-secret";
		ASSERT(IsLogUploadConfigured(settings));
		ASSERT(!IsValidHttpsWebhookUrl("https://hooks example.com/hooks/agent"));
		ASSERT(!IsValidHttpsWebhookUrl("https:///hooks/agent"));
	}
	END_TEST();

	TEST("non-secret settings round trip without bearer token")
	{
		LogUploadSettings settings;
		settings.webhookUrl = "https://hooks.example.com/hooks/agent";
		settings.agentId = "diagnostics";
		settings.bearerToken = "must-not-be-serialized";
		const std::string serialized = SerializeLogWebhookSettings(settings);
		ASSERT(serialized.find(settings.bearerToken) == std::string::npos);
		const auto parsed = ParseLogWebhookSettings(serialized);
		ASSERT(parsed.webhookUrl == settings.webhookUrl);
		ASSERT(parsed.agentId == settings.agentId);
		ASSERT(parsed.bearerToken.empty());
	}
	END_TEST();

	TEST("hook payload is isolated and does not request delivery")
	{
		DiagnosticSummary summary;
		summary.totalMs = 1250;
		const std::string payload = BuildOpenClawHookPayload(summary, "<AGENT_ID>");
		ASSERT(payload.find("\"deliver\":false") != std::string::npos);
		ASSERT(payload.find("\"sessionMode\":\"isolated\"") != std::string::npos);
		ASSERT(payload.find("\"agentId\"") == std::string::npos);
		ASSERT(payload.find("100.76.23.51") == std::string::npos);
		ASSERT(payload.find("X-Log-Token") == std::string::npos);
	}
	END_TEST();

	TEST("configured agent id is JSON escaped")
	{
		const std::string payload = BuildOpenClawHookPayload({}, "agent\"one");
		ASSERT(payload.find("\"agentId\":\"agent\\\"one\"") != std::string::npos);
	}
	END_TEST();

	TEST("cold warm and previous launch deltas are compact")
	{
		DiagnosticSummary summary;
		summary.coldLaunch = false;
		summary.totalMs = 900;
		summary.previousTotalMs = 1250;
		const std::string message = BuildHookMessage(summary);
		ASSERT(message.find("launch=warm") != std::string::npos);
		ASSERT(message.find("totalMs=900") != std::string::npos);
		ASSERT(message.find("previousMs=1250") != std::string::npos);
		ASSERT(message.find("deltaMs=-350") != std::string::npos);
	}
	END_TEST();

	TEST("critical breadcrumbs include timings and sanitize controls")
	{
		DiagnosticSummary summary;
		summary.breadcrumbs.push_back({42, "preflight", "folder ready\nsecond line\ttab"});
		const std::string message = BuildHookMessage(summary);
		ASSERT(message.find("[42ms] preflight: folder ready second line tab") != std::string::npos);
		const std::string payload = BuildOpenClawHookPayload(summary, {});
		ASSERT(payload.find("\\n[42ms]") != std::string::npos);
	}
	END_TEST();

	TEST("breadcrumb count and message size are bounded")
	{
		DiagnosticSummary summary;
		for (int i = 0; i < 100; ++i)
			summary.breadcrumbs.push_back({static_cast<uint64_t>(i), "stage", std::string(500, 'x')});
		const std::string message = BuildHookMessage(summary);
		ASSERT(message.size() <= kMaxHookMessageBytes + 32);
		ASSERT(message.find("[truncated]") != std::string::npos);
	}
	END_TEST();

	TEST("diagnostic text is length bounded")
	{
		const std::string sanitized = SanitizeDiagnosticText(std::string(1000, 'a'));
		ASSERT(sanitized.size() == kMaxDiagnosticDetailBytes);
	}
	END_TEST();

	std::printf("\n=== Results: %d passed, %d failed ===\n", passed, failed);
	return failed == 0 ? 0 : 1;
}
