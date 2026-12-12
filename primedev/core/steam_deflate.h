#pragma once

// Raw DEFLATE (RFC 1951) decoder.
//
// Used for gzip compressed Steam Multi messages and for ZIP entries with the
// deflate compression method.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace NS::Steam::Deflate
{
	// Decompresses a raw DEFLATE stream. `expectedSize` may be 0 when the
	// size is unknown; when non-zero the output must match it exactly.
	bool Inflate(
		const std::uint8_t* data,
		std::size_t size,
		std::size_t expectedSize,
		std::vector<std::uint8_t>& output,
		std::string* error);

	// Decompresses a gzip (RFC 1952) stream.
	bool Gunzip(
		const std::uint8_t* data,
		std::size_t size,
		std::size_t expectedSize,
		std::vector<std::uint8_t>& output,
		std::string* error);
} // namespace NS::Steam::Deflate
