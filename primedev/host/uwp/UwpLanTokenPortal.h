#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <functional>

namespace northstar::uwp
{
	// ---------------------------------------------------------------------
	// Portable policy: no WinSock, no WinRT. Unit-testable on Linux.
	// ---------------------------------------------------------------------

	inline constexpr std::size_t kMaxPortalBodyBytes = 64U * 1024U;
	inline constexpr std::size_t kMaxPortalFieldLength = 4096;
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
		BodyOversized,
		Malformed,
	};

	// Fields accepted by POST /submit. EA remid/sid/bearer and Steam
	// ticket/depotKey; depotKey remains optional.
	struct PortalSubmission
	{
		std::string pin;
		std::string eaRemid;
		std::string eaSid;
		std::string eaBearer;
		std::string steamTicket;
		std::string steamDepotKey;
	};

	// Trims ASCII whitespace and rejects control/non-printable characters.
	inline std::string NormalizeTokenField(std::string_view value)
	{
		std::string result;
		result.reserve(value.size());
		for (const unsigned char ch : value)
		{
			if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
				continue;
			if (ch <= 0x1fU || ch >= 0x7fU)
				return {}; // caller treats empty-after-normalize as invalid
			result.push_back(static_cast<char>(ch));
		}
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

	// Validates and normalizes one POST body against the supplied PIN.
	// Returns Ok only when the submission is fully acceptable; the caller
	// must not persist any field unless Ok is returned.
	inline PortalSubmitResult
	ValidateSubmission(std::string_view body, std::string_view expectedPin, bool pinLockedOut, PortalSubmission& normalized)
	{
		if (pinLockedOut)
			return PortalSubmitResult::LockedOut;
		if (body.size() > kMaxPortalBodyBytes)
			return PortalSubmitResult::BodyOversized;
		if (expectedPin.empty())
			return PortalSubmitResult::Malformed;

		const auto fields = ParseFormBody(body);
		const auto pinIt = fields.find("pin");
		if (pinIt == fields.end() || pinIt->second != expectedPin)
			return PortalSubmitResult::BadPin;

		normalized.pin = pinIt->second;
		const auto eaRemid = fields.find("ea_remid");
		const auto eaSid = fields.find("ea_sid");
		const auto eaBearer = fields.find("ea_bearer");
		const auto steamTicket = fields.find("steam_ticket");
		const auto steamDepotKey = fields.find("steam_depot_key");

		normalized.eaRemid = NormalizeTokenField(eaRemid != fields.end() ? eaRemid->second : std::string_view {});
		normalized.eaSid = NormalizeTokenField(eaSid != fields.end() ? eaSid->second : std::string_view {});
		normalized.eaBearer = NormalizeTokenField(eaBearer != fields.end() ? eaBearer->second : std::string_view {});
		normalized.steamTicket = NormalizeTokenField(steamTicket != fields.end() ? steamTicket->second : std::string_view {});
		normalized.steamDepotKey = NormalizeTokenField(steamDepotKey != fields.end() ? steamDepotKey->second : std::string_view {});

		if (!IsAcceptableTokenField(normalized.eaRemid, true) || !IsAcceptableTokenField(normalized.eaSid, true) ||
			!IsAcceptableTokenField(normalized.eaBearer, true))
			return PortalSubmitResult::MissingEa;
		if (!IsAcceptableTokenField(normalized.steamTicket, true))
			return PortalSubmitResult::MissingSteam;
		if (!IsAcceptableTokenField(normalized.steamDepotKey, false))
			return PortalSubmitResult::FieldUnsafe;
		return PortalSubmitResult::Ok;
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

	// Minimal HTTP/1.1 request parse (request line + Content-Length only).
	// Returns false on malformed input. Body is bounded by kMaxPortalBodyBytes.
	struct HttpRequest
	{
		std::string method;
		std::string path;
		std::string query;
		std::string body;
	};

	inline bool ParseHttpRequest(std::string_view raw, HttpRequest& request)
	{
		const std::size_t headerEnd = raw.find("\r\n\r\n");
		if (headerEnd == std::string_view::npos)
			return false;
		const std::string_view head = raw.substr(0, headerEnd);
		const std::size_t firstLineEnd = head.find("\r\n");
		const std::string_view firstLine = head.substr(0, firstLineEnd);

		const std::size_t sp1 = firstLine.find(' ');
		if (sp1 == std::string_view::npos)
			return false;
		const std::size_t sp2 = firstLine.find(' ', sp1 + 1);
		if (sp2 == std::string_view::npos)
			return false;
		request.method = std::string(firstLine.substr(0, sp1));
		const std::string_view target = firstLine.substr(sp1 + 1, sp2 - sp1 - 1);
		const std::size_t q = target.find('?');
		request.path = std::string(target.substr(0, q));
		request.query = q == std::string_view::npos ? std::string {} : std::string(target.substr(q + 1));

		// Content-Length (case-insensitive header name)
		std::string lower(head);
		std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		std::size_t contentLength = 0;
		const std::size_t cl = lower.find("content-length:");
		if (cl != std::string::npos)
			contentLength = static_cast<std::size_t>(std::strtoul(head.data() + cl + 15, nullptr, 10));
		if (contentLength > kMaxPortalBodyBytes)
			return false;
		request.body = std::string(raw.substr(headerEnd + 4));
		if (request.body.size() > contentLength)
			request.body.resize(contentLength);
		return true;
	}

	// ---------------------------------------------------------------------
	// C-style API for UwpApp.cpp (avoids exposing the class in the header)
	// ---------------------------------------------------------------------
	// Called by UwpApp to start the portal server. onSave is invoked with the
	// normalized submission when validation passes; return true to persist.
	using LanTokenPortalSaveCallback = std::function<bool(const PortalSubmission&)>;

	void StartLanTokenPortal(LanTokenPortalSaveCallback onSave);
	void StopLanTokenPortal();
	bool LanTokenPortalRunning();
	std::string LanTokenPortalUrl();
	std::string LanTokenPortalPin();
} // namespace northstar::uwp
