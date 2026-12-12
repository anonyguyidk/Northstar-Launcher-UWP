#pragma once

// A minimal, dependency free Zstandard decompressor.
//
// Only the subset of the Zstandard format that is required to read Steam
// depot chunks is implemented:
//
//   * Zstandard frames (magic 0xFD2FB528) with a single or multiple blocks,
//   * Raw, RLE and compressed blocks,
//   * Huffman coded literals (1 and 4 stream modes),
//   * FSE coded sequences with the predefined, RLE, compressed and repeat
//     table modes,
//   * Frame content checksums are ignored (the depot chunk carries its own
//     Adler-32 checksum).
//
// The implementation follows the reference decoder in zstd's
// `lib/decompress` and `lib/common` directories.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace NS::Steam::Zstd
{
	// Decompresses a single Zstandard frame.
	//
	// `data` and `size` point at the frame. `expectedSize` is the expected
	// decompressed size; when it is zero the size is read from the frame
	// header.
	//
	// Returns false and fills `error` when the frame is malformed.
	bool
	Decompress(const std::uint8_t* data, std::size_t size, std::size_t expectedSize, std::vector<std::uint8_t>& output, std::string* error);

	// Returns the decompressed size declared by the frame header, or 0 when it
	// is not known.
	std::size_t GetFrameContentSize(const std::uint8_t* data, std::size_t size);
} // namespace NS::Steam::Zstd
