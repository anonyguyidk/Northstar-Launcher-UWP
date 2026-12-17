// Slice 9 isolated tests for the LAN token portal policy.
#include "../../host/uwp/UwpLanTokenPortal.h"

#include <cstdio>
#include <string>
#include <vector>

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

// Feeds a raw request in the given fragment sizes so the incremental parser
// is exercised for header/body fragmentation.
static std::vector<PortalHttpStatus> FeedFragments(const std::string& raw, const std::vector<std::size_t>& fragments)
{
	HttpRequestParser parser;
	std::vector<PortalHttpStatus> statuses;
	std::size_t offset = 0;
	for (const std::size_t fragment : fragments)
	{
		if (offset >= raw.size())
			break;
		const std::size_t count = (std::min)(fragment, raw.size() - offset);
		statuses.push_back(parser.Feed(std::string_view(raw).substr(offset, count)));
		offset += count;
	}
	if (offset < raw.size())
		statuses.push_back(parser.Feed(std::string_view(raw).substr(offset)));
	return statuses;
}

int main()
{
	// ---------------------------------------------------------------
	// Portal service / port
	// ---------------------------------------------------------------
	TEST("Portal binds the fixed LAN service name on port 8471")
	{
		ASSERT(kPortalPort == 8471);
		ASSERT(std::string(kPortalServiceName) == "8471");
		ASSERT(BuildPortalUrl("192.168.1.10") == "http://192.168.1.10:8471");
		ASSERT(BuildPortalUrl("") == "");
	}
	END_TEST();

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
		ASSERT(sub.pin == "123456");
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
		ASSERT(ValidateSubmission("pin=123456&ea_remid=R", "12", false, sub) == PortalSubmitResult::Malformed);
	}
	END_TEST();

	TEST("ValidateSubmission rejects oversized credential fields")
	{
		PortalSubmission sub;
		const std::string longRemid(kMaxPortalRemidLength + 1, 'r');
		const std::string longBearer(kMaxPortalBearerLength + 1, 'b');
		const std::string longTicket(kMaxPortalSteamFieldLength + 1, 't');
		ASSERT(
			ValidateSubmission("pin=123456&ea_remid=" + longRemid + "&ea_sid=S&ea_bearer=B&steam_ticket=T", "123456", false, sub) ==
			PortalSubmitResult::FieldOversized);
		ASSERT(
			ValidateSubmission("pin=123456&ea_remid=R&ea_sid=S&ea_bearer=" + longBearer + "&steam_ticket=T", "123456", false, sub) ==
			PortalSubmitResult::FieldOversized);
		ASSERT(
			ValidateSubmission("pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=" + longTicket, "123456", false, sub) ==
			PortalSubmitResult::FieldOversized);
	}
	END_TEST();

	TEST("ValidateSubmission rejects unsafe credential fields")
	{
		PortalSubmission sub;
		ASSERT(
			ValidateSubmission("pin=123456&ea_remid=R%01M&ea_sid=S&ea_bearer=B&steam_ticket=T", "123456", false, sub) ==
			PortalSubmitResult::FieldUnsafe);
		ASSERT(
			ValidateSubmission("pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=%C3%A9", "123456", false, sub) ==
			PortalSubmitResult::FieldUnsafe);
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Java-UWP request/PIN conventions and field aliases
	// ---------------------------------------------------------------
	TEST("ValidateSubmission accepts the remid/uid bearer and sid aliases")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&uid=REMID&sid=SID&bearer=QV0bearer&ticket=eyJticket";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.eaRemid == "REMID");
		ASSERT(sub.eaSid == "SID");
		ASSERT(sub.eaBearer == "QV0bearer");
		ASSERT(sub.steamTicket == "eyJticket");
	}
	END_TEST();

	TEST("ValidateSubmission accepts the Steam username alias")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=eyJt&username=player";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.steamUsername == "player");
	}
	END_TEST();

	TEST("ValidateSubmission accepts optional logs bearer token field")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&logs_bearer_token=ABC123";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.logsBearerToken == "ABC123");
		ASSERT(sub.clearLogsBearerToken == false);
	}
	END_TEST();

	TEST("ValidateSubmission accepts logs bearer token aliases")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&logs_bearer=XYZ789";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.logsBearerToken == "XYZ789");
	}
	END_TEST();

	TEST("ValidateSubmission accepts clear logs bearer token checkbox")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&logs_bearer_clear=1";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.clearLogsBearerToken == true);
		ASSERT(sub.logsBearerToken.empty());
	}
	END_TEST();

	TEST("ValidateSubmission accepts multiple truthy values for clear checkbox")
	{
		PortalSubmission sub;
		for (const char* val : {"1", "true", "on", "yes"})
		{
			const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&logs_bearer_clear=" + std::string(val);
			ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
			ASSERT(sub.clearLogsBearerToken == true);
		}
	}
	END_TEST();

	TEST("ValidateSubmission rejects oversized logs bearer token")
	{
		PortalSubmission sub;
		const std::string longToken(kMaxPortalBearerLength + 1, 'b');
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&logs_bearer_token=" + longToken;
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::FieldOversized);
	}
	END_TEST();

	TEST("ValidateSubmission rejects unsafe logs bearer token")
	{
		PortalSubmission sub;
		ASSERT(
			ValidateSubmission(
				"pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&logs_bearer_token=bad%01token", "123456", false, sub) ==
			PortalSubmitResult::FieldUnsafe);
	}
	END_TEST();

	TEST("ValidateSubmission accepts missing logs bearer token field")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.logsBearerToken.empty());
		ASSERT(sub.clearLogsBearerToken == false);
	}
	END_TEST();

	TEST("ValidateSubmission accepts a valid HTTPS webhook URL")
	{
		PortalSubmission sub;
		const std::string body =
			"pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&webhook_url=https://hooks.example.com/hooks/agent";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.webhookUrl == "https://hooks.example.com/hooks/agent");
	}
	END_TEST();

	TEST("ValidateSubmission rejects invalid HTTP and placeholder webhook URLs")
	{
		PortalSubmission sub;
		ASSERT(
			ValidateSubmission(
				"pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&webhook_url=http://hooks.example.com/hook",
				"123456",
				false,
				sub) == PortalSubmitResult::InvalidWebhookUrl);
		ASSERT(
			ValidateSubmission(
				"pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&webhook_url=https://<YOUR-PUBLIC-HOST>/hooks/agent",
				"123456",
				false,
				sub) == PortalSubmitResult::InvalidWebhookUrl);
	}
	END_TEST();

	TEST("ValidateSubmission rejects an oversized webhook URL")
	{
		PortalSubmission sub;
		const std::string longUrl(kMaxLogWebhookUrlLength + 1, 'x');
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&webhook_url=https://" + longUrl;
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::FieldOversized);
	}
	END_TEST();

	TEST("ValidateSubmission leaves a blank webhook URL blank")
	{
		PortalSubmission sub;
		const std::string body = "pin=123456&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T&webhook_url=";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.webhookUrl.empty());
	}
	END_TEST();

	TEST("ValidateSubmission accepts a query-string PIN for POST /submit")
	{
		PortalSubmission sub;
		const std::string body = "ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T";
		ASSERT(ValidateSubmission(body, "pin=123456", "123456", false, sub) == PortalSubmitResult::Ok);
		// A form PIN wins over the query PIN.
		ASSERT(
			ValidateSubmission("pin=654321&ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T", "pin=123456", "123456", false, sub) ==
			PortalSubmitResult::BadPin);
	}
	END_TEST();

	TEST("ValidateSubmission never keeps secrets in a failure result")
	{
		PortalSubmission sub;
		const std::string body = "pin=000000&ea_remid=SECRET_REMID&ea_sid=SECRET_SID&ea_bearer=QV0SECRET&steam_ticket=eyJSECRET";
		ASSERT(ValidateSubmission(body, "123456", false, sub) == PortalSubmitResult::BadPin);
		// The failed submission must not carry any of the submitted values.
		ASSERT(sub.eaRemid.empty());
		ASSERT(sub.eaSid.empty());
		ASSERT(sub.eaBearer.empty());
		ASSERT(sub.steamTicket.empty());
		ASSERT(sub.pin.empty());
	}
	END_TEST();

	TEST("PortalSubmitMessage never contains a submitted secret")
	{
		const std::string message = PortalSubmitMessage(PortalSubmitResult::BadPin);
		ASSERT(message.find("QV0") == std::string::npos);
		ASSERT(message.find("eyJ") == std::string::npos);
		ASSERT(message == "Invalid PIN");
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
		const std::string raw = "POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\npin=123456";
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
		ASSERT(!ParseHttpRequest("GET / HTTP/2.0\r\n\r\n", req));
		ASSERT(!ParseHttpRequest("GET relative HTTP/1.1\r\n\r\n", req));
		ASSERT(!ParseHttpRequest("GET / HTTP/1.1\r\nBroken Header\r\n\r\n", req));
		// A well-formed request without a body is still valid.
		ASSERT(ParseHttpRequest("GET / HTTP/1.1\r\n\r\n", req));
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

	TEST("ParseHttpRequest rejects chunked bodies")
	{
		HttpRequest req;
		ASSERT(!ParseHttpRequest("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", req));
	}
	END_TEST();

	TEST("HttpRequestParser completes when the body arrives after the headers")
	{
		// The old implementation stopped reading at the header terminator, so
		// a body delivered in a later fragment was lost.
		HttpRequestParser parser;
		ASSERT(parser.Feed("POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\n") == PortalHttpStatus::Incomplete);
		ASSERT(parser.Feed("pin=123456") == PortalHttpStatus::Complete);
		ASSERT(parser.Request().body == "pin=123456");
		ASSERT(parser.Request().method == "POST");
		ASSERT(parser.Request().path == "/submit");
	}
	END_TEST();

	TEST("HttpRequestParser completes with a one-byte-at-a-time request")
	{
		const std::string raw = "POST /submit HTTP/1.1\r\nHost: x\r\nContent-Length: 10\r\n\r\npin=123456";
		const auto statuses = FeedFragments(raw, {1});
		ASSERT(!statuses.empty());
		ASSERT(statuses.back() == PortalHttpStatus::Complete);
	}
	END_TEST();

	TEST("HttpRequestParser completes with a fragmented header")
	{
		const std::string raw = "POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\npin=123456";
		const auto statuses = FeedFragments(raw, {3, 7, 5, 11});
		ASSERT(statuses.back() == PortalHttpStatus::Complete);
	}
	END_TEST();

	TEST("HttpRequestParser completes with the body split across fragments")
	{
		const std::string raw = "POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\npin=123456";
		HttpRequestParser parser;
		ASSERT(parser.Feed("POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\npin=12") == PortalHttpStatus::Incomplete);
		ASSERT(parser.Feed("3456") == PortalHttpStatus::Complete);
		ASSERT(parser.Request().body == "pin=123456");
	}
	END_TEST();

	TEST("HttpRequestParser reports an incomplete request at end of stream")
	{
		HttpRequestParser parser;
		ASSERT(parser.Feed("POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\npin=12", true) == PortalHttpStatus::Invalid);
	}
	END_TEST();

	TEST("HttpRequestParser rejects an oversized header block")
	{
		HttpRequestParser parser;
		const std::string headers = "GET / HTTP/1.1\r\nX-Pad: " + std::string(kMaxPortalHeaderBytes, 'p') + "\r\n\r\n";
		ASSERT(parser.Feed(headers) == PortalHttpStatus::TooLarge);
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Request routing
	// ---------------------------------------------------------------
	TEST("RoutePortalRequest only serves GET / and POST /submit")
	{
		ASSERT(RoutePortalRequest("GET", "/") == PortalRoute::Form);
		ASSERT(RoutePortalRequest("POST", "/submit") == PortalRoute::Submit);
		// A PIN is never validated for GET, so GET /submit is not a submit route.
		ASSERT(RoutePortalRequest("GET", "/submit") == PortalRoute::NotFound);
		ASSERT(RoutePortalRequest("POST", "/") == PortalRoute::NotFound);
		ASSERT(RoutePortalRequest("HEAD", "/") == PortalRoute::NotFound);
		ASSERT(RoutePortalRequest("GET", "/other") == PortalRoute::NotFound);
	}
	END_TEST();

	TEST("Only POST /submit validates the PIN")
	{
		// A GET request never reaches the validation helper, so a missing or
		// wrong PIN on a GET cannot fail; only the submit route validates.
		HttpRequest getRequest;
		ASSERT(ParseHttpRequest("GET /?pin=wrong HTTP/1.1\r\nHost: x\r\n\r\n", getRequest));
		ASSERT(RoutePortalRequest(getRequest.method, getRequest.path) == PortalRoute::Form);
		ASSERT(getRequest.query.find("pin=wrong") != std::string::npos);

		HttpRequest postRequest;
		ASSERT(ParseHttpRequest("POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\npin=123456", postRequest));
		ASSERT(RoutePortalRequest(postRequest.method, postRequest.path) == PortalRoute::Submit);
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Incremental parser edge cases
	// ---------------------------------------------------------------
	TEST("HttpRequestParser reports Incomplete while the headers are still arriving")
	{
		HttpRequestParser parser;
		ASSERT(parser.Feed("POST /submit HTTP/1.1\r\nContent-Len") == PortalHttpStatus::Incomplete);
		ASSERT(parser.Feed("gth: 10\r\n") == PortalHttpStatus::Incomplete);
		ASSERT(parser.Feed("\r\n") == PortalHttpStatus::Incomplete);
		ASSERT(parser.Feed("pin=123456") == PortalHttpStatus::Complete);
		ASSERT(parser.Request().body == "pin=123456");
	}
	END_TEST();

	TEST("HttpRequestParser accepts a body split one byte at a time after the headers")
	{
		const std::string raw = "POST /submit HTTP/1.1\r\nContent-Length: 10\r\n\r\npin=123456";
		HttpRequestParser parser;
		std::size_t headerEnd = raw.find("\r\n\r\n") + 4;
		ASSERT(parser.Feed(raw.substr(0, headerEnd)) == PortalHttpStatus::Incomplete);
		for (std::size_t i = headerEnd; i < raw.size(); ++i)
		{
			const PortalHttpStatus status = parser.Feed(raw.substr(i, 1));
			if (i + 1 < raw.size())
				ASSERT(status == PortalHttpStatus::Incomplete);
			else
				ASSERT(status == PortalHttpStatus::Complete);
		}
		ASSERT(parser.Request().body == "pin=123456");
	}
	END_TEST();

	TEST("HttpRequestParser rejects a duplicate Content-Length header")
	{
		HttpRequestParser parser;
		ASSERT(parser.Feed("POST /submit HTTP/1.1\r\nContent-Length: 4\r\nContent-Length: 4\r\n\r\nbody") == PortalHttpStatus::Invalid);
	}
	END_TEST();

	TEST("HttpRequestParser rejects a non-numeric Content-Length")
	{
		HttpRequestParser parser;
		ASSERT(parser.Feed("POST /submit HTTP/1.1\r\nContent-Length: abc\r\n\r\n") == PortalHttpStatus::Invalid);
	}
	END_TEST();

	TEST("HttpRequestParser rejects a body larger than the declared Content-Length cap")
	{
		// The declared length is capped, so a body that claims more than the
		// cap is rejected before any body byte is buffered.
		HttpRequestParser parser;
		const std::string raw = "POST /submit HTTP/1.1\r\nContent-Length: 99999999\r\n\r\n";
		ASSERT(parser.Feed(raw) == PortalHttpStatus::Invalid);
	}
	END_TEST();

	TEST("HttpRequestParser ignores extra bytes after a complete request")
	{
		HttpRequestParser parser;
		ASSERT(parser.Feed("GET / HTTP/1.1\r\n\r\nGARBAGE") == PortalHttpStatus::Complete);
		ASSERT(parser.Feed("more") == PortalHttpStatus::Complete);
		ASSERT(parser.Request().path == "/");
	}
	END_TEST();

	TEST("HttpRequestParser tolerates header whitespace and folding-free extra spaces")
	{
		HttpRequestParser parser;
		ASSERT(parser.Feed("POST /submit HTTP/1.1\r\nContent-Length:   4  \r\n\r\nbody") == PortalHttpStatus::Complete);
		ASSERT(parser.Request().body == "body");
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Query-string PIN handling
	// ---------------------------------------------------------------
	TEST("ValidateSubmission falls back to the query PIN when the body has none")
	{
		PortalSubmission sub;
		const std::string body = "ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T";
		ASSERT(ValidateSubmission(body, "pin=123456", "123456", false, sub) == PortalSubmitResult::Ok);
		ASSERT(sub.pin == "123456");
	}
	END_TEST();

	TEST("ValidateSubmission rejects a wrong query PIN")
	{
		PortalSubmission sub;
		const std::string body = "ea_remid=R&ea_sid=S&ea_bearer=B&steam_ticket=T";
		ASSERT(ValidateSubmission(body, "pin=000000", "123456", false, sub) == PortalSubmitResult::BadPin);
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Portal form page
	// ---------------------------------------------------------------
	TEST("BuildFormHtml never contains the PIN")
	{
		// The PIN is only shown on the launcher screen. Embedding it in the
		// served page would let any host on the LAN read it with GET / and
		// defeat the PIN gate.
		const std::string html = BuildFormHtml("", "", "", "", "", "", "", "", "", "", "");
		ASSERT(html.find("123456") == std::string::npos);
		ASSERT(html.find("PIN: <strong>") == std::string::npos);
		// The page still asks for the PIN in the form.
		ASSERT(html.find("name=\"pin\"") != std::string::npos);
		ASSERT(html.find("six-digit PIN shown on the launcher") != std::string::npos);
	}
	END_TEST();

	TEST("BuildFormHtml never echoes a credential value")
	{
		const std::string html =
			BuildFormHtml("SECRET_REMID", "SECRET_SID", "QV0SECRET_BEARER", "eyJSECRET_TICKET", "SECRET_USER", "SECRET_DEPOT", "", "", "", "", "");
		ASSERT(html.find("SECRET_REMID") == std::string::npos);
		ASSERT(html.find("SECRET_SID") == std::string::npos);
		ASSERT(html.find("QV0SECRET_BEARER") == std::string::npos);
		ASSERT(html.find("eyJSECRET_TICKET") == std::string::npos);
		ASSERT(html.find("SECRET_USER") == std::string::npos);
		ASSERT(html.find("SECRET_DEPOT") == std::string::npos);
		// It only reports whether each field is configured.
		ASSERT(html.find("Configured") != std::string::npos);
	}
	END_TEST();

	TEST("BuildFormHtml reports an unset field without leaking anything")
	{
		const std::string html = BuildFormHtml("", "", "", "", "", "", "", "", "", "", "");
		ASSERT(html.find("Not set") != std::string::npos);
		ASSERT(html.find("Configured") == std::string::npos);
	}
	END_TEST();

	TEST("BuildFormHtml posts to the submit route")
	{
		const std::string html = BuildFormHtml("", "", "", "", "", "", "", "", "", "", "");
		ASSERT(html.find("method=\"POST\" action=\"/submit\"") != std::string::npos);
	}
	END_TEST();

	TEST("BuildFormHtml includes logs bearer token field and clear checkbox")
	{
		const std::string html = BuildFormHtml("", "", "", "", "", "", "EXISTING_TOKEN", "https://hooks.example.com/hooks/agent", "", "", "");
		ASSERT(html.find("Logs Bearer Token") != std::string::npos);
		ASSERT(html.find("name=\"logs_bearer_token\"") != std::string::npos);
		ASSERT(html.find("name=\"logs_bearer_clear\"") != std::string::npos);
		ASSERT(html.find("value=\"1\"") != std::string::npos);
		ASSERT(html.find("Clear stored token") != std::string::npos);
		ASSERT(html.find("Configured") != std::string::npos);
	}
	END_TEST();

	TEST("BuildFormHtml shows Not set when logs bearer token is empty")
	{
		const std::string html = BuildFormHtml("", "", "", "", "", "", "", "https://hooks.example.com/hooks/agent", "", "", "");
		ASSERT(html.find("Not set") != std::string::npos);
		ASSERT(html.find("Configured") == std::string::npos);
	}
	END_TEST();

	TEST("BuildFormHtml includes webhook URL as an editable field")
	{
		const std::string html = BuildFormHtml("", "", "", "", "", "", "", "https://hooks.example.com/hooks/agent", "", "", "");
		ASSERT(html.find("https://hooks.example.com/hooks/agent") != std::string::npos);
		ASSERT(html.find("name=\"webhook_url\"") != std::string::npos);
		ASSERT(html.find("readonly") == std::string::npos);
		ASSERT(html.find("Leave blank to keep current URL; HTTPS only.") != std::string::npos);
	}
	END_TEST();

	// ---------------------------------------------------------------
	// Summary
	// ---------------------------------------------------------------
	std::printf("\n%d passed, %d failed\n", passed, failed);
	return failed == 0 ? 0 : 1;
}
