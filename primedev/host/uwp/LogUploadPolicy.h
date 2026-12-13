#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace northstar::uwp
{
	inline constexpr std::string_view kDefaultLogWebhookUrl = "";
	inline constexpr std::string_view kDefaultLogAgentId = "";
	inline constexpr std::size_t kMaxLogWebhookUrlLength = 2048;
	inline constexpr std::size_t kMaxDiagnosticBreadcrumbs = 24;
	inline constexpr std::size_t kMaxDiagnosticDetailBytes = 240;
	inline constexpr std::size_t kMaxHookMessageBytes = 6000;

	struct LogUploadSettings
	{
		std::string webhookUrl {kDefaultLogWebhookUrl};
		std::string bearerToken;
		std::string agentId {kDefaultLogAgentId};
	};

	struct DiagnosticBreadcrumb
	{
		uint64_t elapsedMs = 0;
		std::string stage;
		std::string detail;
	};

	struct DiagnosticSummary
	{
		bool coldLaunch = true;
		uint64_t totalMs = 0;
		std::optional<uint64_t> previousTotalMs;
		std::vector<DiagnosticBreadcrumb> breadcrumbs;
	};

	inline bool IsPlaceholder(std::string_view value)
	{
		return value.find('<') != std::string_view::npos || value.find('>') != std::string_view::npos;
	}

	inline bool IsValidHttpsWebhookUrl(std::string_view url)
	{
		if (!url.starts_with("https://") || url.size() <= 8 || url.size() > kMaxLogWebhookUrlLength || IsPlaceholder(url))
			return false;
		const std::string_view authority =
			url.substr(8, url.find('/', 8) == std::string_view::npos ? std::string_view::npos : url.find('/', 8) - 8);
		if (authority.empty())
			return false;
		return std::all_of(url.begin(), url.end(), [](unsigned char ch) { return ch > 0x20U && ch < 0x7fU; });
	}

	inline bool IsLogUploadConfigured(LogUploadSettings const& settings)
	{
		return IsValidHttpsWebhookUrl(settings.webhookUrl) && !settings.bearerToken.empty();
	}

	inline std::string SerializeLogWebhookSettings(LogUploadSettings const& settings)
	{
		return "url=" + settings.webhookUrl + "\nagentId=" + settings.agentId + "\n";
	}

	inline LogUploadSettings ParseLogWebhookSettings(std::string_view text)
	{
		LogUploadSettings settings;
		std::size_t offset = 0;
		while (offset <= text.size())
		{
			const std::size_t end = text.find('\n', offset);
			const std::string_view line = text.substr(offset, end == std::string_view::npos ? text.size() - offset : end - offset);
			const std::size_t equals = line.find('=');
			if (equals != std::string_view::npos)
			{
				const std::string_view key = line.substr(0, equals);
				const std::string_view value = line.substr(equals + 1);
				if (key == "url" && value.size() <= 2048)
					settings.webhookUrl = std::string(value);
				else if (key == "agentId" && value.size() <= 128)
					settings.agentId = std::string(value);
			}
			if (end == std::string_view::npos)
				break;
			offset = end + 1;
		}
		return settings;
	}

	inline std::string JsonEscape(std::string_view value)
	{
		static constexpr char hex[] = "0123456789abcdef";
		std::string escaped;
		escaped.reserve(value.size() + 16);
		for (const unsigned char ch : value)
		{
			switch (ch)
			{
			case '\\':
				escaped += "\\\\";
				break;
			case '"':
				escaped += "\\\"";
				break;
			case '\b':
				escaped += "\\b";
				break;
			case '\f':
				escaped += "\\f";
				break;
			case '\n':
				escaped += "\\n";
				break;
			case '\r':
				escaped += "\\r";
				break;
			case '\t':
				escaped += "\\t";
				break;
			default:
				if (ch < 0x20U || ch == 0x7fU)
				{
					escaped += "\\u00";
					escaped.push_back(hex[ch >> 4]);
					escaped.push_back(hex[ch & 0x0fU]);
				}
				else
					escaped.push_back(static_cast<char>(ch));
				break;
			}
		}
		return escaped;
	}

	inline std::string SanitizeDiagnosticText(std::string_view value)
	{
		std::string result;
		result.reserve((std::min)(value.size(), kMaxDiagnosticDetailBytes));
		bool lastWasSpace = false;
		for (const unsigned char ch : value)
		{
			if (result.size() >= kMaxDiagnosticDetailBytes)
				break;
			const bool whitespace = ch <= 0x20U || ch == 0x7fU;
			if (whitespace)
			{
				if (!lastWasSpace && !result.empty())
					result.push_back(' ');
				lastWasSpace = true;
				continue;
			}
			result.push_back(static_cast<char>(ch));
			lastWasSpace = false;
		}
		while (!result.empty() && result.back() == ' ')
			result.pop_back();
		return result;
	}

	inline std::string BuildHookMessage(DiagnosticSummary const& summary)
	{
		std::string message = "Northstar UWP diagnostic summary\nlaunch=";
		message += summary.coldLaunch ? "cold" : "warm";
		message += " totalMs=" + std::to_string(summary.totalMs);
		if (summary.previousTotalMs)
		{
			const int64_t delta = static_cast<int64_t>(summary.totalMs) - static_cast<int64_t>(*summary.previousTotalMs);
			message += " previousMs=" + std::to_string(*summary.previousTotalMs) + " deltaMs=" + std::to_string(delta);
		}
		const std::size_t count = (std::min)(summary.breadcrumbs.size(), kMaxDiagnosticBreadcrumbs);
		for (std::size_t i = 0; i < count; ++i)
		{
			const auto& breadcrumb = summary.breadcrumbs[i];
			std::string line = "\n[" + std::to_string(breadcrumb.elapsedMs) + "ms] " + SanitizeDiagnosticText(breadcrumb.stage);
			const std::string detail = SanitizeDiagnosticText(breadcrumb.detail);
			if (!detail.empty())
				line += ": " + detail;
			if (message.size() + line.size() > kMaxHookMessageBytes)
			{
				message += "\n[truncated]";
				break;
			}
			message += line;
		}
		return message;
	}

	inline std::string BuildOpenClawHookPayload(DiagnosticSummary const& summary, std::string_view agentId)
	{
		std::string payload = "{\"message\":\"" + JsonEscape(BuildHookMessage(summary)) +
							  "\",\"name\":\"Northstar UWP diagnostics\",\"deliver\":false,\"sessionMode\":\"isolated\"";
		if (!agentId.empty() && !IsPlaceholder(agentId))
			payload += ",\"agentId\":\"" + JsonEscape(agentId) + "\"";
		payload += "}";
		return payload;
	}
} // namespace northstar::uwp
