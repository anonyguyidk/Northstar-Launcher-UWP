#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <string>
#include <string_view>

namespace northstar::uwp
{
	// Defense in depth for free-form diagnostic messages. Secret-entry paths do
	// not log values at all; this additionally redacts common accidental forms.
	inline std::string RedactDiagnosticText(std::string_view text)
	{
		std::string clean;
		clean.reserve(text.size());
		for (const unsigned char ch : text)
			clean.push_back(ch >= 0x20 && ch < 0x7f ? static_cast<char>(ch) : ' ');

		const std::string_view keys[] = {"pin=", "token=", "ticket=", "remid=", "sid=", "bearer=", "depot_key="};
		for (const auto key : keys)
		{
			std::size_t offset = 0;
			while ((offset = clean.find(key, offset)) != std::string::npos)
			{
				const std::size_t value = offset + key.size();
				const std::size_t end = clean.find_first_of(" &;\t", value);
				clean.replace(offset, (end == std::string::npos ? clean.size() : end) - offset, std::string(key) + "[redacted]");
				offset += key.size() + 10;
			}
		}

		// EA bearer and Steam JWT inputs have distinctive prefixes. Never allow
		// either to survive in a breadcrumb, even without a key/value label.
		for (const std::string_view prefix : {std::string_view("QV0"), std::string_view("eyJ")})
		{
			std::size_t offset = 0;
			while ((offset = clean.find(prefix, offset)) != std::string::npos)
			{
				const std::size_t end = clean.find_first_of(" &;\t", offset);
				clean.replace(offset, (end == std::string::npos ? clean.size() : end) - offset, "[redacted]");
				offset += 10;
			}
		}
		return clean;
	}

	inline bool AppendFlushedBreadcrumb(std::filesystem::path const& path, std::string_view milestone) noexcept
	{
		try
		{
			std::ofstream stream(path, std::ios::app);
			stream << RedactDiagnosticText(milestone) << '\n';
			stream.flush();
			const bool flushed = stream.good();
			stream.close();
			return flushed && !stream.fail();
		}
		catch (...)
		{
			return false;
		}
	}
} // namespace northstar::uwp
