#pragma once

// Minimal single-entry ZIP extractor for Steam depot chunks.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace NS::Steam::Zip
{
	// Extracts the single entry of a ZIP archive. Both the "stored" (method 0)
	// and "deflate" (method 8) compression methods are supported. The entry's
	// CRC-32 is written to `crc32`.
	bool ExtractSingleEntry(
		const std::uint8_t* data,
		std::size_t size,
		std::vector<std::uint8_t>& output,
		std::uint32_t& crc32,
		std::string* error);
} // namespace NS::Steam::Zip
