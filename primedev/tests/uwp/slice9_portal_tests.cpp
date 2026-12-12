// Slice 9 isolated tests for the LAN token portal policy.
#include "../../host/uwp/UwpLanTokenPortal.h"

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
	// ---------------------------------------------------------------
	// Token field normalization
	// ---------------------------------------------------------------
	TEST("NormalizeTokenField strips spaces, tabs, CR, LF")
	{
		ASSERT(NormalizeTokenField("  QV0abc123 \t\r\n") == "QV0abc123");
		ASSERT(NormalizeTokenField("eyJ\nhbGci\r\nOiJ") == "eyJhbGciOiJ");
		ASSERT(NormalizeTokenField("") == "");
		ASSERT(NormalizeTokenField("   \t\r\n  ") == "");
	}
	END_TEST();

	TEST("NormalizeTokenField rejects control and non-ASCII bytes")
	{
		ASSERT(NormalizeTokenField("abc\x01xyz") == "");
		ASSERT(NormalizeTokenField("abc\x7fxyz") == "");
		ASSERT(NormalizeTokenField("abc\x80xyz") == "");
	}
	END_TEST();

	TEST("IsAcceptableTokenField enforces required and length")
	{
		ASSERT(IsAcceptableTokenField("QV0abc", true));
		ASSERT(!IsAcceptableTokenField("", true));
		ASSERT(IsAcceptableTokenField("", false));
		ASSERT(!IsAcceptableTokenField(std::string(kMaxPortalFieldLength + 1, 'x'), false));
		ASSERT(IsAcceptableTokenField(std::string(kMaxPortalFieldLength, 'x'), false));
	}
	END_TEST();

	// ---------------------------------------------------------------
	// URL decoding
	// ---------------------------------------------------------------
	TEST("UrlDecode handles plus, percent, and passthrough")
	{
		ASSERT(UrlDecode("hello+world") == "hello world");
		ASSERT(UrlDecode("QV0%2B%2F%3D") == "QV0+/=");
		ASSERT(UrlDecode("plain") == "plain");
		ASSERT(UrlDecode("a%41b") == "aAb");
		ASSERT(UrlDecode("%zz") == "%zz"); // invalid hex passthrough
	}
	END_TEST();

	TEST("ParseFormBody splits key/value pairs")
	{
		const auto fields = ParseFormBody("pin=123456&ea_remid=QV0abc&steam_ticket=eyJ%2Btest");
		ASSERT(fields.at("pin") == "123456");
		ASSERT(fields.at("ea_remid") == "QV0abc");
		ASSERT(fields.at("steam_ticket") == "eyJ+test");
		ASSERT(fields.find("missing") == fields.end());
	}
	END_TEST();

	TEST("ParseFormBody handles empty pairs and empty values")
	{
		const auto fields = ParseFormBody("a=1&&b=&c=3");
		ASSERT(fields.at("a") == "1");
		ASSERT(fields.at("b") == "");
		ASSERT(fields.at("c") == "3");
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Submission validation
	// ---------------------------------------------------------------
	TEST("ValidateSubmission accepts valid full submission")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=REMID&ea_sid=SID&ea_bearer=QV0token&steam_ticket=TICKET&steam_depot_key=KEY";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.eaRemid == "REMID");
		ASSERT(sub.eaSid == "SID");
		ASSERT(sub.eaBearer == "QV0token");
		ASSERT(sub.steamTicket == "TICKET");
		ASSERT(sub.steamDepotKey == "KEY");
	}
	END_TEST();

	TEST("ValidateSubmission accepts missing optional depot key")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.steamDepotKey.empty());
	}
	END_TEST();

	TEST("ValidateSubmission rejects wrong PIN")
	{
		PortalSubmission sub;
		const std::string body = "pin=000000&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::BadPin);
	}
	END_TEST();

	TEST("ValidateSubmission rejects missing PIN")
	{
		PortalSubmission sub;
		const std::string body = "ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::BadPin);
	}
	END_TEST();

	TEST("ValidateSubmission rejects locked-out peer")
	{
		PortalSubmission sub;
		ASSERT(ValidateSubmission("pin=123456", "123456", true, sub) == PortalSubmitResult::LockedOut);
	}
	END_TEST();

	TEST("ValidateSubmission rejects oversized body")
	{
		PortalSubmission sub;
		const std::string body(kMaxPortalBodyBytes + 1, 'x');
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::BodyOversized);
	}
	END_TEST();

	TEST("ValidateSubmission rejects missing EA fields")
	{
		PortalSubmission sub;
		ASSERT(ValidateSubmission("pin=123456&ea_sid=S&ea_bearer=B&steam_ticket=T", "123456", false, sub) == PortalSubmitResult::MissingEa);
		ASSERT(
			ValidateSubmission("pin=123456&ea_remid=R&ea_bearer=B&steam_ticket=T", "123456", false, sub) == PortalSubmitResult::MissingEa);
		ASSERT(ValidateSubmission("pin=123456&ea_remid=R&ea_sid=S&steam_ticket=T", "123456", false, sub) == PortalSubmitResult::MissingEa);
	}
	END_TEST();

	TEST("ValidateSubmission rejects missing Steam ticket")
	{
		PortalSubmission sub;
		ASSERT(ValidateSubmission("pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B", "123456", false, sub) == PortalSubmitResult::MissingSteam);
	}
	END_TEST();

	TEST("ValidateSubmission normalizes whitespace in token fields")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=+REMID+&ea_sid=+SID+&ea_bearer=QV0%0D%0Atoken&steam_ticket=+TICKET+";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.eaRemid == "REMID");
		ASSERT(sub.eaSid == "SID");
		ASSERT(sub.eaBearer == "QV0token");
		ASSERT(sub.steamTicket == "TICKET");
	}
	END_TEST();

	TEST("ValidateSubmission rejects empty PIN expectation")
	{
		PortalSubmission sub;
		ASSERT(ValidateSubmission("pin=&ea_remid=R", "", false, sub) == PortalSubmitResult::Malformed);
	}
	END_TEST();

	// ---------------------------------------------------------------
	// HTML escaping
	// ---------------------------------------------------------------
	TEST("HtmlEscape escapes special characters")
	{
		ASSERT(HtmlEscape("<script>alert('xss')</script>") == "&lt;script&gt;alert(&#39;xss&#39;)&lt;/script&gt;");
		ASSERT(HtmlEscape("a&b") == "a&amp;b");
		ASSERT(HtmlEscape("say \"hello\"") == "say &quot;hello&quot;");
		ASSERT(HtmlEscape("plain text 123") == "plain text 123");
	}
	END_TEST();

	// ---------------------------------------------------------------
	// PIN lockout
	// ---------------------------------------------------------------
	TEST("PinLockoutTracker allows up to kMaxPinFailures then locks")
	{
		PinLockoutTracker tracker;
		ASSERT(!tracker.IsLocked(1000));
		for (int i = 0; i < kMaxPinFailures - 1; ++i)
		{
			tracker.NoteFailure(1000);
			ASSERT(!tracker.IsLocked(1000));
		}
		tracker.NoteFailure(1000);
		ASSERT(tracker.IsLocked(1000));
		ASSERT(!tracker.IsLocked(1000 + kPinLockoutBaseMs + 1));
	}
	END_TEST();

	TEST("PinLockoutTracker escalates lockout duration")
	{
		PinLockoutTracker tracker;
		// First lockout
		for (int i = 0; i < kMaxPinFailures; ++i)
			tracker.NoteFailure(1000);
		ASSERT(tracker.lockedUntilMs == 1000 + kPinLockoutBaseMs);
		// Reset and trigger second lockout
		tracker.lockedUntilMs = 0;
		for (int i = 0; i < kMaxPinFailures; ++i)
			tracker.NoteFailure(2000);
		ASSERT(tracker.lockedUntilMs == 2000 + kPinLockoutBaseMs * 2);
	}
	END_TEST();

	TEST("PinLockoutTracker resets on success")
	{
		PinLockoutTracker tracker;
		for (int i = 0; i < kMaxPinFailures; ++i)
			tracker.NoteFailure(1000);
		ASSERT(tracker.IsLocked(1000));
		tracker.NoteSuccess();
		ASSERT(!tracker.IsLocked(1000));
		ASSERT(tracker.failures == 0);
		ASSERT(tracker.lockouts == 0);
	}
	END_TEST();

	// ---------------------------------------------------------------
	// HTTP request parsing
	// ---------------------------------------------------------------
	TEST("ParseHttpRequest parses GET with query")
	{
		HttpRequest req;
		ASSERT(ParseHttpRequest("GET /submit?pin=123 HTTP/1.1\r\nHost: x\r\n\r\n", req));
		ASSERT(req.method == "GET");
		ASSERT(req.path == "/submit");
		ASSERT(req.query == "pin=123");
		ASSERT(req.body.empty());
	}
	END_TEST();

	TEST("ParseHttpRequest parses POST with body")
	{
		HttpRequest req;
		const std::string raw = "POST /submit HTTP/1.1\r\nContent-Length: 11\r\n\r\npin=123456";
		ASSERT(ParseHttpRequest(raw, req));
		ASSERT(req.method == "POST");
		ASSERT(req.path == "/submit");
		ASSERT(req.body == "pin=123456");
	}
	END_TEST();

	TEST("ParseHttpRequest rejects malformed request line")
	{
		HttpRequest req;
		ASSERT(!ParseHttpRequest("GARBAGE\r\n\r\n", req));
		ASSERT(!ParseHttpRequest("GET\r\n\r\n", req));
	}
	END_TEST();

	TEST("ParseHttpRequest rejects oversized Content-Length")
	{
		HttpRequest req;
		const std::string raw = "POST / HTTP/1.1\r\nContent-Length: " + std::to_string(kMaxPortalBodyBytes + 1) + "\r\n\r\n";
		ASSERT(!ParseHttpRequest(raw, req));
	}
	END_TEST();

	TEST("ParseHttpRequest handles case-insensitive Content-Length")
	{
		HttpRequest req;
		ASSERT(ParseHttpRequest("POST / HTTP/1.1\r\ncontent-length: 5\r\n\r\nhello", req));
		ASSERT(req.body == "hello");
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Summary
	// ---------------------------------------------------------------
	std::printf("\n%d passed, %d failed\n", passed, failed);
	return failed == 0 ? 0 : 1;
}
