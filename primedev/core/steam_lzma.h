#pragma once

// Self-contained LZMA1 decoder used for Steam "VZa" depot chunks.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace NS::Steam::Lzma
{
	// Decodes a raw LZMA1 stream.
	//
	// `properties` is the 5 byte LZMA properties header (1 byte encoding
	// lc/lp/pb followed by the 4 byte little endian dictionary size).
	// `compressed` is the raw LZMA stream (the range coder data, without the
	// properties header). `outputSize` is the exact expected output size.
	bool Decode(
		const std::uint8_t* properties,
		std::size_t propertiesSize,
		const std::uint8_t* compressed,
		std::size_t compressedSize,
		std::size_t outputSize,
		std::vector<std::uint8_t>& output,
		std::string* error);
} // namespace NS::Steam::Lzma
