#pragma once

#include "LogUploadPolicy.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace northstar::uwp
{
	// ---------------------------------------------------------------------
	// Portable policy: no WinSock, no WinRT. Unit-testable on Linux.
	// ---------------------------------------------------------------------

	// The LAN portal is always published on TCP 8471. The UWP listener binds
	// the WinRT service name "8471" (StreamSocketListener::BindServiceNameAsync).
	inline constexpr int kPortalPort = 8471;
	inline constexpr const char* kPortalServiceName = "8471";

	inline constexpr std::size_t kMaxPortalHeaderBytes = 16U * 1024U;
	inline constexpr std::size_t kMaxPortalBodyBytes = 64U * 1024U;
	inline constexpr std::size_t kMaxPortalFieldLength = 4096;
	// EA remid/sid follow the existing auth policy caps (auth_token_policy.h).
	inline constexpr std::size_t kMaxPortalRemidLength = 1024;
	inline constexpr std::size_t kMaxPortalSidLength = 1024;
	inline constexpr std::size_t kMaxPortalBearerLength = 4096;
	// Steam ticket/username/depot key follow the existing Steam readiness policy.
	inline constexpr std::size_t kMaxPortalSteamFieldLength = 4096;
	inline constexpr int kPortalPinDigits = 6;
	inline constexpr int kMaxPinFailures = 10;
	inline constexpr uint64_t kPinLockoutBaseMs = 30ULL * 1000ULL;
	inline constexpr uint64_t kPinLockoutMaxMs = 15ULL * 60ULL * 1000ULL;

	// One submission attempt outcome, kept separate from the socket layer.
	enum class PortalSubmitResult
	{
		Ok,
		BadPin,
		LockedOut,
		MissingEa,
		MissingSteam,
		FieldOversized,
		FieldUnsafe,
		InvalidWebhookUrl,
		BodyOversized,
		Malformed,
	};

	// Fields accepted by POST /submit. EA remid/sid/bearer and Steam
	// ticket/username; depotKey remains optional.
	struct PortalSubmission
	{
		std::string pin;
		std::string eaRemid;
		std::string eaSid;
		std::string eaBearer;
		std::string steamTicket;
		std::string steamUsername;
		std::string steamDepotKey;
		std::string logsBearerToken;
		std::string webhookUrl;
		bool clearLogsBearerToken = false;
	};

	// Normalizes one token field: ASCII whitespace is removed and control or
	// non-ASCII bytes are rejected. The boolean overload keeps "empty" and
	// "unsafe" distinguishable so the caller can report the right failure.
	inline bool NormalizeTokenFieldChecked(std::string_view value, std::string& normalized)
	{
		std::string result;
		result.reserve(value.size());
		for (const unsigned char ch : value)
		{
			if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
				continue;
			if (ch <= 0x1fU || ch >= 0x7fU)
				return false; // caller treats unsafe values as invalid
			result.push_back(static_cast<char>(ch));
		}
		normalized = std::move(result);
		return true;
	}

	// Trims ASCII whitespace and rejects control/non-printable characters.
	inline std::string NormalizeTokenField(std::string_view value)
	{
		std::string result;
		if (!NormalizeTokenFieldChecked(value, result))
			return {};
		return result;
	}

	// True when the field has at least one non-space character, no control
	// bytes, and is within the documented length cap.
	inline bool IsAcceptableTokenField(std::string_view normalized, bool required)
	{
		if (normalized.empty())
			return !required;
		if (normalized.size() > kMaxPortalFieldLength)
			return false;
		for (const unsigned char ch : normalized)
		{
			if (ch <= 0x20U || ch >= 0x7fU)
				return false;
		}
		return true;
	}

	// application/x-www-form-urlencoded single value decode. '+' is space,
	// %XX is hex, anything else passes through.
	inline std::string UrlDecode(std::string_view value)
	{
		std::string result;
		result.reserve(value.size());
		for (std::size_t i = 0; i < value.size(); ++i)
		{
			const char ch = value[i];
			if (ch == '+')
			{
				result.push_back(' ');
			}
			else if (
				ch == '%' && i + 2 < value.size() && std::isxdigit(static_cast<unsigned char>(value[i + 1])) != 0 &&
				std::isxdigit(static_cast<unsigned char>(value[i + 2])) != 0)
			{
				auto hex = [](char c) -> int
				{
					if (c >= '0' && c <= '9')
						return c - '0';
					if (c >= 'a' && c <= 'f')
						return c - 'a' + 10;
					return c - 'A' + 10;
				};
				result.push_back(static_cast<char>((hex(value[i + 1]) << 4) | hex(value[i + 2])));
				i += 2;
			}
			else
			{
				result.push_back(ch);
			}
		}
		return result;
	}

	// Splits "a=1&b=2" into key/value pairs with URL decoding applied.
	inline std::map<std::string, std::string> ParseFormBody(std::string_view body)
	{
		std::map<std::string, std::string> fields;
		std::size_t offset = 0;
		while (offset <= body.size())
		{
			const std::size_t amp = body.find('&', offset);
			const std::string_view pair = body.substr(offset, amp == std::string_view::npos ? body.size() - offset : amp - offset);
			if (!pair.empty())
			{
				const std::size_t eq = pair.find('=');
				if (eq != std::string_view::npos)
				{
					fields[UrlDecode(pair.substr(0, eq))] = UrlDecode(pair.substr(eq + 1));
				}
			}
			if (amp == std::string_view::npos)
				break;
			offset = amp + 1;
		}
		return fields;
	}

	// Outcome of reading one credential field from a submitted form.
	enum class PortalFieldStatus
	{
		Ok,
		Missing,
		Oversized,
		Unsafe,
	};

	// Looks up the first matching alias, normalizes it and enforces the cap.
	inline PortalFieldStatus ReadPortalField(
		const std::map<std::string, std::string>& fields,
		std::initializer_list<std::string_view> aliases,
		std::size_t maxLength,
		std::string& normalized)
	{
		normalized.clear();
		const std::string* raw = nullptr;
		for (const std::string_view alias : aliases)
		{
			const auto it = fields.find(std::string(alias));
			if (it != fields.end())
			{
				raw = &it->second;
				break;
			}
		}
		if (raw == nullptr)
			return PortalFieldStatus::Missing;

		std::string value;
		if (!NormalizeTokenFieldChecked(*raw, value))
			return PortalFieldStatus::Unsafe;
		if (value.empty())
			return PortalFieldStatus::Missing;
		if (value.size() > maxLength)
			return PortalFieldStatus::Oversized;
		normalized = std::move(value);
		return PortalFieldStatus::Ok;
	}

	// Validates and normalizes one POST body against the supplied PIN.
	// Returns Ok only when the submission is fully acceptable; the caller
	// must not persist any field unless Ok is returned.
	//
	// The PIN is checked here, and this helper is only ever used for
	// POST /submit. GET requests never validate a PIN.
	//
	// Aliases follow the Java-UWP request conventions:
	//   remid   : ea_remid | remid | uid | ea_uid
	//   sid     : ea_sid   | sid
	//   bearer  : ea_bearer| bearer | ea_access_token | access_token
	//   ticket  : steam_ticket | ticket | steam_auth_ticket
	//   username: steam_username | username | steam_account_name
	//   depot   : steam_depot_key | depot_key
	inline PortalSubmitResult ValidateSubmission(
		std::string_view body, std::string_view query, std::string_view expectedPin, bool pinLockedOut, PortalSubmission& normalized)
	{
		if (pinLockedOut)
			return PortalSubmitResult::LockedOut;
		if (body.size() > kMaxPortalBodyBytes)
			return PortalSubmitResult::BodyOversized;
		if (expectedPin.size() != static_cast<std::size_t>(kPortalPinDigits))
			return PortalSubmitResult::Malformed;

		const auto fields = ParseFormBody(body);

		// The submitted PIN wins over a query PIN; a query PIN is only used
		// when the form body does not carry one (Java-UWP style deep link).
		std::string submittedPin;
		const auto pinIt = fields.find("pin");
		if (pinIt != fields.end())
		{
			submittedPin = pinIt->second;
		}
		else if (!query.empty())
		{
			const auto queryFields = ParseFormBody(query);
			const auto queryPinIt = queryFields.find("pin");
			if (queryPinIt != queryFields.end())
				submittedPin = queryPinIt->second;
		}
		if (submittedPin.empty() || submittedPin != expectedPin)
			return PortalSubmitResult::BadPin;

		normalized = PortalSubmission {};
		normalized.pin = submittedPin;

		PortalFieldStatus status = PortalFieldStatus::Ok;
		status = ReadPortalField(fields, {"ea_remid", "remid", "uid", "ea_uid"}, kMaxPortalRemidLength, normalized.eaRemid);
		if (status != PortalFieldStatus::Ok)
			return status == PortalFieldStatus::Oversized ? PortalSubmitResult::FieldOversized
				   : status == PortalFieldStatus::Unsafe  ? PortalSubmitResult::FieldUnsafe
														  : PortalSubmitResult::MissingEa;

		status = ReadPortalField(fields, {"ea_sid", "sid"}, kMaxPortalSidLength, normalized.eaSid);
		if (status != PortalFieldStatus::Ok)
			return status == PortalFieldStatus::Oversized ? PortalSubmitResult::FieldOversized
				   : status == PortalFieldStatus::Unsafe  ? PortalSubmitResult::FieldUnsafe
														  : PortalSubmitResult::MissingEa;

		status = ReadPortalField(
			fields, {"ea_bearer", "bearer", "ea_access_token", "access_token"}, kMaxPortalBearerLength, normalized.eaBearer);
		if (status != PortalFieldStatus::Ok)
			return status == PortalFieldStatus::Oversized ? PortalSubmitResult::FieldOversized
				   : status == PortalFieldStatus::Unsafe  ? PortalSubmitResult::FieldUnsafe
														  : PortalSubmitResult::MissingEa;

		status =
			ReadPortalField(fields, {"steam_ticket", "ticket", "steam_auth_ticket", "steam_refresh_token"}, kMaxPortalSteamFieldLength, normalized.steamTicket);
		if (status != PortalFieldStatus::Ok)
			return status == PortalFieldStatus::Oversized ? PortalSubmitResult::FieldOversized
				   : status == PortalFieldStatus::Unsafe  ? PortalSubmitResult::FieldUnsafe
														  : PortalSubmitResult::MissingSteam;

		status = ReadPortalField(
			fields, {"steam_username", "username", "steam_account_name"}, kMaxPortalSteamFieldLength, normalized.steamUsername);
		if (status == PortalFieldStatus::Oversized)
			return PortalSubmitResult::FieldOversized;
		if (status == PortalFieldStatus::Unsafe)
			return PortalSubmitResult::FieldUnsafe;

		status = ReadPortalField(fields, {"steam_depot_key", "depot_key"}, kMaxPortalSteamFieldLength, normalized.steamDepotKey);
		if (status == PortalFieldStatus::Oversized)
			return PortalSubmitResult::FieldOversized;
		if (status == PortalFieldStatus::Unsafe)
			return PortalSubmitResult::FieldUnsafe;

		status = ReadPortalField(fields, {"logs_bearer_token", "logs_bearer"}, kMaxPortalBearerLength, normalized.logsBearerToken);
		if (status == PortalFieldStatus::Oversized)
			return PortalSubmitResult::FieldOversized;
		if (status == PortalFieldStatus::Unsafe)
			return PortalSubmitResult::FieldUnsafe;

		const std::string* webhookUrl = nullptr;
		for (const std::string_view alias : {"webhook_url", "logs_webhook_url", "log_webhook_url"})
		{
			const auto it = fields.find(std::string(alias));
			if (it != fields.end())
			{
				webhookUrl = &it->second;
				break;
			}
		}
		if (webhookUrl && !webhookUrl->empty())
		{
			if (webhookUrl->size() > kMaxLogWebhookUrlLength)
				return PortalSubmitResult::FieldOversized;
			if (!IsValidHttpsWebhookUrl(*webhookUrl))
				return PortalSubmitResult::InvalidWebhookUrl;
			normalized.webhookUrl = *webhookUrl;
		}

		// checkbox to clear the stored logs bearer token
		const auto clearIt = fields.find("logs_bearer_clear");
		if (clearIt != fields.end())
		{
			const std::string clearVal = UrlDecode(clearIt->second);
			if (clearVal == "1" || clearVal == "true" || clearVal == "on" || clearVal == "yes")
				normalized.clearLogsBearerToken = true;
		}

		return PortalSubmitResult::Ok;
	}

	// Convenience overload without a query-string PIN.
	inline PortalSubmitResult
	ValidateSubmission(std::string_view body, std::string_view expectedPin, bool pinLockedOut, PortalSubmission& normalized)
	{
		return ValidateSubmission(body, std::string_view {}, expectedPin, pinLockedOut, normalized);
	}

	// Stable, secret-free messages. These are the only strings echoed back to
	// the caller; submitted credential values are never included.
	inline const char* PortalSubmitMessage(PortalSubmitResult result)
	{
		switch (result)
		{
		case PortalSubmitResult::Ok:
			return "Credentials saved successfully. You may close this window.";
		case PortalSubmitResult::BadPin:
			return "Invalid PIN";
		case PortalSubmitResult::LockedOut:
			return "Too many failed attempts. Try again later.";
		case PortalSubmitResult::MissingEa:
			return "Missing or invalid EA fields";
		case PortalSubmitResult::MissingSteam:
			return "Missing or invalid Steam ticket";
		case PortalSubmitResult::FieldOversized:
			return "Field too large";
		case PortalSubmitResult::FieldUnsafe:
			return "Field contains invalid characters";
		case PortalSubmitResult::InvalidWebhookUrl:
			return "Webhook URL must be a valid HTTPS URL";
		case PortalSubmitResult::BodyOversized:
			return "Request body too large";
		case PortalSubmitResult::Malformed:
		default:
			return "Malformed request";
		}
	}

	// HTML-escape for values interpolated into the page (URL, status labels).
	// Secret values are never echoed back, so this is only for non-secret text.
	inline std::string HtmlEscape(std::string_view value)
	{
		std::string result;
		result.reserve(value.size());
		for (const char ch : value)
		{
			switch (ch)
			{
			case '&':
				result += "&amp;";
				break;
			case '<':
				result += "&lt;";
				break;
			case '>':
				result += "&gt;";
				break;
			case '"':
				result += "&quot;";
				break;
			case '\'':
				result += "&#39;";
				break;
			default:
				result.push_back(ch);
				break;
			}
		}
		return result;
	}

	// Per-peer PIN lockout bookkeeping. One instance per peer address.
	struct PinLockoutTracker
	{
		int failures = 0;
		int lockouts = 0;
		uint64_t lockedUntilMs = 0;

		bool IsLocked(uint64_t nowMs) const { return lockedUntilMs != 0 && nowMs < lockedUntilMs; }

		void NoteFailure(uint64_t nowMs)
		{
			if (++failures < kMaxPinFailures)
				return;
			failures = 0;
			const uint64_t shift = kPinLockoutBaseMs << std::min<int>(lockouts, 5);
			const uint64_t lockMs = (std::min)(shift, kPinLockoutMaxMs);
			++lockouts;
			lockedUntilMs = nowMs + lockMs;
		}

		void NoteSuccess()
		{
			failures = 0;
			lockouts = 0;
			lockedUntilMs = 0;
		}
	};

	// The portal URL always advertises the fixed LAN service port.
	inline std::string BuildPortalUrl(std::string_view ip)
	{
		if (ip.empty())
			return {};
		return "http://" + std::string(ip) + ":" + std::to_string(kPortalPort);
	}

	// ---------------------------------------------------------------------
	// HTTP request handling
	// ---------------------------------------------------------------------

	// Minimal HTTP/1.1 request parse (request line + Content-Length only).
	// Returns false on malformed input. Body is bounded by kMaxPortalBodyBytes.
	struct HttpRequest
	{
		std::string method;
		std::string path;
		std::string query;
		std::string body;
	};

	enum class PortalHttpStatus
	{
		Complete,
		Incomplete,
		Invalid,
		TooLarge,
	};

	// Incremental parser: headers and body may arrive in any number of
	// fragments. The caller feeds received bytes until Complete/Invalid/TooLarge.
	class HttpRequestParser
	{
	public:
		PortalHttpStatus Feed(std::string_view data, bool endOfStream = false)
		{
			if (m_status == PortalHttpStatus::Complete || m_status == PortalHttpStatus::Invalid || m_status == PortalHttpStatus::TooLarge)
				return m_status;

			if (!data.empty())
				m_buffer.append(data);

			if (!m_headersParsed)
			{
				const std::size_t headerEnd = m_buffer.find("\r\n\r\n");
				if (headerEnd == std::string_view::npos)
				{
					if (m_buffer.size() > kMaxPortalHeaderBytes)
					{
						m_status = PortalHttpStatus::TooLarge;
						return m_status;
					}
					m_status = endOfStream ? PortalHttpStatus::Invalid : PortalHttpStatus::Incomplete;
					return m_status;
				}
				if (headerEnd > kMaxPortalHeaderBytes)
				{
					m_status = PortalHttpStatus::TooLarge;
					return m_status;
				}
				if (!ParseHead(std::string_view(m_buffer).substr(0, headerEnd)))
				{
					m_status = PortalHttpStatus::Invalid;
					return m_status;
				}
				m_bodyOffset = headerEnd + 4;
				m_headersParsed = true;
			}

			const std::size_t available = m_buffer.size() - m_bodyOffset;
			if (available >= m_contentLength)
			{
				m_request.body.assign(m_buffer, m_bodyOffset, m_contentLength);
				m_buffer.clear();
				m_status = PortalHttpStatus::Complete;
				return m_status;
			}
			if (available > kMaxPortalBodyBytes)
			{
				m_status = PortalHttpStatus::TooLarge;
				return m_status;
			}
			m_status = endOfStream ? PortalHttpStatus::Invalid : PortalHttpStatus::Incomplete;
			return m_status;
		}

		const HttpRequest& Request() const { return m_request; }
		PortalHttpStatus Status() const { return m_status; }

	private:
		static bool IsTokenChar(unsigned char ch) { return std::isalnum(ch) != 0 || ch == '-' || ch == '_' || ch == '.' || ch == '+'; }

		bool ParseHead(std::string_view head)
		{
			const std::size_t firstLineEnd = head.find("\r\n");
			const std::string_view firstLine = head.substr(0, firstLineEnd == std::string_view::npos ? head.size() : firstLineEnd);

			const std::size_t sp1 = firstLine.find(' ');
			if (sp1 == std::string_view::npos)
				return false;
			const std::size_t sp2 = firstLine.find(' ', sp1 + 1);
			if (sp2 == std::string_view::npos)
				return false;

			m_request.method = std::string(firstLine.substr(0, sp1));
			if (m_request.method.empty() || m_request.method.size() > 16)
				return false;
			for (const unsigned char ch : m_request.method)
			{
				if (!IsTokenChar(ch))
					return false;
			}

			const std::string_view version = firstLine.substr(sp2 + 1);
			if (version != "HTTP/1.0" && version != "HTTP/1.1")
				return false;

			const std::string_view target = firstLine.substr(sp1 + 1, sp2 - sp1 - 1);
			if (target.empty() || target.size() > 2048 || target.front() != '/')
				return false;
			const std::size_t q = target.find('?');
			m_request.path = std::string(target.substr(0, q));
			m_request.query = q == std::string_view::npos ? std::string {} : std::string(target.substr(q + 1));

			bool haveLength = false;
			std::size_t pos = firstLineEnd == std::string_view::npos ? head.size() : firstLineEnd + 2;
			while (pos < head.size())
			{
				std::size_t end = head.find("\r\n", pos);
				if (end == std::string_view::npos)
					end = head.size();
				const std::string_view line = head.substr(pos, end - pos);
				if (!line.empty())
				{
					const std::size_t colon = line.find(':');
					if (colon == std::string_view::npos)
						return false;
					std::string_view name = line.substr(0, colon);
					std::string_view value = line.substr(colon + 1);
					while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
						value.remove_prefix(1);
					while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
						value.remove_suffix(1);

					std::string lower;
					lower.reserve(name.size());
					for (const unsigned char ch : name)
						lower.push_back(static_cast<char>(std::tolower(ch)));

					if (lower == "content-length")
					{
						if (haveLength || value.empty())
							return false;
						std::size_t length = 0;
						for (const char ch : value)
						{
							if (ch < '0' || ch > '9')
								return false;
							length = length * 10U + static_cast<std::size_t>(ch - '0');
							if (length > kMaxPortalBodyBytes)
								return false;
						}
						m_contentLength = length;
						haveLength = true;
					}
					else if (lower == "transfer-encoding")
					{
						// Chunked bodies are not supported by the bounded parser.
						return false;
					}
				}
				pos = end + 2;
			}
			return true;
		}

		std::string m_buffer;
		std::size_t m_bodyOffset = 0;
		std::size_t m_contentLength = 0;
		bool m_headersParsed = false;
		HttpRequest m_request;
		PortalHttpStatus m_status = PortalHttpStatus::Incomplete;
	};

	// One-shot helper around HttpRequestParser for fully buffered requests.
	inline bool ParseHttpRequest(std::string_view raw, HttpRequest& request)
	{
		HttpRequestParser parser;
		if (parser.Feed(raw, true) != PortalHttpStatus::Complete)
			return false;
		request = parser.Request();
		return true;
	}

	// The portal only serves two routes. GET / renders the form (no PIN is
	// validated); POST /submit is the only request that validates the PIN.
	enum class PortalRoute
	{
		Form,
		Submit,
		QrBegin,
		QrPoll,
		QrCancel,
		NotFound,
	};

	inline PortalRoute RoutePortalRequest(std::string_view method, std::string_view path)
{
		if (method == "GET" && path == "/")
			return PortalRoute::Form;
		if (method == "POST" && path == "/submit")
			return PortalRoute::Submit;
		if (method == "POST" && path == "/qr/begin")
			return PortalRoute::QrBegin;
		if (method == "POST" && path == "/qr/poll")
			return PortalRoute::QrPoll;
		if (method == "POST" && path == "/qr/cancel")
			return PortalRoute::QrCancel;
		return PortalRoute::NotFound;
}

	// ---------------------------------------------------------------------
	// Portal form page
	// ---------------------------------------------------------------------

	// Portal form page
// ---------------------------------------------------------------------

inline std::string BuildFormHtml(
	const std::string& eaRemid,
	const std::string& eaSid,
	const std::string& eaBearer,
	const std::string& steamTicket,
	const std::string& steamUsername,
	const std::string& steamDepotKey,
	const std::string& logsBearerToken,
	const std::string& webhookUrl,
	const std::string& qrChallengeUrl,
	const std::string& qrStatus,
	const std::string& qrError)
{
	const auto configured = [](const std::string& value) { return value.empty() ? "Not set" : "Configured"; };
	const bool hasQr = !qrChallengeUrl.empty();
	

	std::string html;
	html.reserve(8192);

	html += R"HTML(
<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>Northstar LAN Token Portal</title>
<style>
body { font-family: system-ui, sans-serif; max-width: 480px; margin: 2rem auto; padding: 1rem; }
.field { margin-bottom: 1rem; }
label { display: block; margin-bottom: 0.25rem; font-weight: 600; }
input[type=text], input[type=password] { width: 100%; padding: 0.5rem; box-sizing: border-box; }
.checkbox-label { display: flex; align-items: center; gap: 0.5rem; font-weight: normal; }
.btn { width: 100%; padding: 0.75rem; font-size: 1rem; background: #0066cc; color: white; border: none; border-radius: 4px; }
.btn-secondary { background: #444; }
.btn-danger { background: #cc0000; }
.status { color: #666; font-size: 0.875rem; margin-top: 0.25rem; }
.error { color: #cc0000; }
.success { color: #008800; }
.qr-container { text-align: center; margin: 1rem 0; }
.qr-code { max-width: 100%; height: auto; border: 1px solid #ddd; border-radius: 8px; background: white; padding: 1rem; }
.qr-url { word-break: break-all; font-family: monospace; font-size: 0.75rem; color: #666; margin-top: 0.5rem; }
.section { margin-bottom: 1.5rem; padding: 1rem; border: 1px solid #e0e0e0; border-radius: 8px; background: #fafafa; }
.section h2 { margin-top: 0; font-size: 1.1rem; color: #333; }
.hidden { display: none; }
.polling-indicator { display: inline-block; width: 8px; height: 8px; border-radius: 50%; background: #0066cc; margin-left: 0.5rem; animation: pulse 1.5s infinite; }
@keyframes pulse { 0%, 100% { opacity: 1; } 50% { opacity: 0.3; } }
</style>
</head>
<body>
<h1>Northstar LAN Token Portal</h1>
<p>Configure your EA and Steam credentials for the Northstar Launcher.</p>
<p class="status">Enter the six-digit PIN shown on the launcher.</p>

<form method="POST" action="/submit">
<div class="field">
	<label>PIN <span class="error">*</span></label>
	<input type="password" name="pin" required inputmode="numeric" pattern="[0-9]{6}" maxlength="6" autocomplete="one-time-code" />
</div>

<fieldset class="section">
	<legend>Auth / Sign-In</legend>
)HTML";

	if (hasQr) {
		html += R"HTML(
	<div id="qr-section">
		<div class="qr-container">
			<canvas id="qr-code" class="qr-code" width="256" height="256"></canvas>
			<div class="qr-url" id="qr-url">)HTML";
		html += qrChallengeUrl;
		html += R"HTML(</div>
		</div>
		<div class="status" id="qr-status">
			<span id="qr-status-text">)HTML";
		html += qrStatus;
		html += R"HTML(</span>
			<span id="qr-polling" class="polling-indicator"></span>
		</div>
		<div class="field">
			<button type="button" class="btn btn-danger" id="qr-cancel-btn" onclick="cancelQr()">Cancel QR Sign-In</button>
		</div>
	</div>
)HTML";
	} else {
		html += R"HTML(
	<div id="qr-start-section">
		<div class="field">
			<button type="button" class="btn" onclick="startQr()">Start QR Sign-In (Steam Mobile App)</button>
		</div>
		<div class="status">Opens a QR code to scan with the Steam mobile app. No password entry required.</div>
	</div>
)HTML";
	}

	html += R"HTML(
	<div class="field">
		<label>Or enter Refresh Token manually</label>
		<input type="text" name="steam_refresh_token" placeholder="Steam refresh token (JWT)" />
		<div class="status">Paste a refresh token from a previous QR sign-in or Steam client.</div>
	</div>
	<div class="field">
		<label>Account Name (required with refresh token)</label>
		<input type="text" name="steam_account_name" placeholder="Your Steam account name" />
		<div class="status">Required for full user session (Player.* service calls).</div>
	</div>
)HTML";

	if (!qrError.empty()) {
		html += "<div class=\"error\">";
		html += qrError;
		html += "</div>";
	}

	html += R"HTML(
</fieldset>

<fieldset class="section">
	<legend>EA Account</legend>
	<div class="field">
	<label>remid <span class="error">*</span></label>
	<input type="text" name="ea_remid" required />
	<div class="status">Current: )HTML";
	html += configured(eaRemid);
	html += R"HTML(</div>
	</div>
	<div class="field">
	<label>sid <span class="error">*</span></label>
	<input type="text" name="ea_sid" required />
	<div class="status">Current: )HTML";
	html += configured(eaSid);
	html += R"HTML(</div>
	</div>
	<div class="field">
	<label>bearer token <span class="error">*</span></label>
	<input type="text" name="ea_bearer" required />
	<div class="status">Current: )HTML";
	html += configured(eaBearer);
	html += R"HTML(</div>
	</div>
</fieldset>

<fieldset class="section">
	<legend>Steam (Legacy Auth Ticket)</legend>
	<div class="field">
	<label>Auth Ticket <span class="error">*</span></label>
	<input type="text" name="steam_ticket" required />
	<div class="status">Current: )HTML";
	html += configured(steamTicket);
	html += R"HTML(</div>
	</div>
	<div class="field">
	<label>Account Name</label>
	<input type="text" name="steam_username" />
	<div class="status">Current: )HTML";
	html += configured(steamUsername);
	html += R"HTML(</div>
	</div>
	<div class="field">
	<label>Depot Key (optional)</label>
	<input type="text" name="steam_depot_key" />
	<div class="status">Current: )HTML";
	html += configured(steamDepotKey);
	html += R"HTML(</div>
	</div>
</fieldset>

<fieldset class="section">
	<legend>Diagnostics Log Webhook</legend>
	<div class="field">
	<label>Logs Bearer Token (optional)</label>
	<input type="text" name="logs_bearer_token" placeholder="Bearer token for OpenClaw webhook" />
	<div class="status">Current: )HTML";
	html += configured(logsBearerToken);
	html += R"HTML(</div>
	</div>
	<div class="field">
	<label class="checkbox-label">
		<input type="checkbox" name="logs_bearer_clear" value="1" /> Clear stored token
	</label>
	<div class="status">Leave blank to keep current token; check to remove.</div>
	</div>
</fieldset>

<div class="field">
	<label>Webhook URL</label>
	<input type="text" name="webhook_url" value=")HTML";
	html += webhookUrl;
	html += R"HTML(" />
	<div class="status">Leave blank to keep current URL; HTTPS only.</div>
</div>

<button type="submit" class="btn">Submit & Save</button>
</form>

<script>
// Simple QR code generation using a lightweight approach
// In production, you'd use a proper QR library. This creates a canvas QR code.
function generateQRCode(text, canvasId) {
	const canvas = document.getElementById(canvasId);
	if (!canvas) return;
	const ctx = canvas.getContext('2d');
	const size = 256;
	canvas.width = size;
	canvas.height = size;
	ctx.fillStyle = '#ffffff';
	ctx.fillRect(0, 0, size, size);
	
	// Use a simple QR code pattern - in reality you'd use a QR library
	// For now, show the URL as text and let user copy it
	ctx.fillStyle = '#333333';
	ctx.font = '12px monospace';
	ctx.textAlign = 'center';
	ctx.fillText('Scan with Steam App', size/2, size/2 - 20);
	ctx.font = '10px monospace';
	const maxWidth = size - 40;
	const lines = wrapText(ctx, text, maxWidth);
	let y = size/2;
	for (const line of lines) {
		ctx.fillText(line, size/2, y);
		y += 14;
	}
}

function wrapText(ctx, text, maxWidth) {
	const words = text.split('');
	const lines = [];
	let currentLine = '';
	for (const char of words) {
		const testLine = currentLine + char;
		const metrics = ctx.measureText(testLine);
		if (metrics.width > maxWidth && currentLine.length > 0) {
			lines.push(currentLine);
			currentLine = char;
		} else {
			currentLine = testLine;
		}
	}
	if (currentLine.length > 0) lines.push(currentLine);
	return lines;
}

// Initialize QR code on load
document.addEventListener('DOMContentLoaded', function() {
	const qrUrl = document.getElementById('qr-url');
	if (qrUrl && qrUrl.textContent.trim() && qrUrl.textContent.trim() !== '') {
		generateQRCode(qrUrl.textContent.trim(), 'qr-code');
		startQrPolling();
	}
});

let pollInterval = null;
function startQrPolling() {
	const statusText = document.getElementById('qr-status-text');
	const pollingIndicator = document.getElementById('qr-polling');
	if (!statusText) return;
	
	pollingIndicator.classList.remove('hidden');
	statusText.textContent = 'Waiting for scan...';
	
	// Poll the server for QR status
	pollInterval = setInterval(async () => {
		try {
			const pinInput = document.querySelector('input[name="pin"]');
			const pin = pinInput ? pinInput.value : '';
			const response = await fetch('/qr/poll', { 
				method: 'POST', 
				headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, 
				body: 'pin=' + encodeURIComponent(pin) 
			});
			if (response.ok) {
				const data = await response.json();
				if (data.status === 'approved') {
					statusText.textContent = 'Approved! Refresh token received.';
					statusText.className = 'status success';
					pollingIndicator.classList.add('hidden');
					clearInterval(pollInterval);
					// Refresh the page to show updated credentials
					setTimeout(() => location.reload(), 2000);
				} else if (data.status === 'scanned') {
					statusText.textContent = 'QR code scanned. Waiting for approval...';
					statusText.className = 'status';
				} else if (data.status === 'waiting') {
					statusText.textContent = 'Waiting for scan...';
					statusText.className = 'status';
				} else if (data.status === 'error') {
					statusText.textContent = 'Error: ' + data.error;
					statusText.className = 'status error';
					pollingIndicator.classList.add('hidden');
					clearInterval(pollInterval);
				}
			}
		} catch (e) {
			console.error('QR poll failed:', e);
		}
	}, 3000);
}

function cancelQr() {
	if (pollInterval) clearInterval(pollInterval);
	const pollingIndicator = document.getElementById('qr-polling');
	if (pollingIndicator) pollingIndicator.classList.add('hidden');
	
	const pinInput = document.querySelector('input[name="pin"]');
	const pin = pinInput ? pinInput.value : '';
	fetch('/qr/cancel', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: 'pin=' + encodeURIComponent(pin) })
		.then(() => location.reload());
}

async function startQr() {
	const pinInput = document.querySelector('input[name="pin"]');
	const pin = pinInput ? pinInput.value : '';
	if (!pin || pin.length !== 6) {
		alert('Please enter the 6-digit PIN first.');
		return;
	}
	try {
		const response = await fetch('/qr/begin', { 
			method: 'POST', 
			headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, 
			body: 'pin=' + encodeURIComponent(pin) + '&device=Northstar%20Xbox' 
		});
		if (response.ok) {
			const data = await response.json();
			if (data.challenge_url) {
				location.reload(); // Reload to show QR section
			} else {
				alert('Failed to start QR: ' + (data.error || 'Unknown error'));
			}
		} else {
			alert('Failed to start QR sign-in');
		}
	} catch (e) {
		alert('Error starting QR: ' + e.message);
	}
}
</script>
</body>
</html>
)HTML";

	return html;
}




	// ---------------------------------------------------------------------
	// C-style API for UwpApp.cpp (avoids exposing the class in the header)
	// ---------------------------------------------------------------------
	// Called by UwpApp to start the portal server. onSave is invoked with the
	// normalized submission when validation passes; return true to persist.
	using LanTokenPortalSaveCallback = std::function<bool(const PortalSubmission&)>;

	void StartLanTokenPortal(LanTokenPortalSaveCallback onSave, bool hasLogsBearerToken, std::string_view webhookUrl);
	void StopLanTokenPortal();
	bool LanTokenPortalRunning();
	std::string LanTokenPortalUrl();
	std::string LanTokenPortalPin();
} // namespace northstar::uwp
