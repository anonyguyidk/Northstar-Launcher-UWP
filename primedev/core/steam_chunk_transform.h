#pragma once

// Decryption and decompression of Steam depot chunks.
//
// A chunk is delivered as: [16 byte AES-256-ECB encrypted IV][AES-256-CBC
// ciphertext with PKCS#7 padding]. The decrypted payload is one of:
//   * "VSZa" - a zstd frame wrapped in a VZstd container,
//   * "VZa"  - an LZMA stream wrapped in a VZip container,
//   * "PK\x03\x04" - a single-entry ZIP archive.
// The decompressed chunk is verified against the manifest's Adler-32 checksum
// (computed with a ZERO seed, not zlib's seed of one).

#include <cstdint>
#include <string>
#include <vector>

namespace NS::Steam
{
	// The compression applied to a depot chunk.
	enum class ChunkCompression
	{
		Unknown,
		Zstd,
		Lzma,
		Zip,
	};

	// A decrypted + decompressed depot chunk.
	struct TransformedChunk
	{
		std::vector<std::uint8_t> data;
		ChunkCompression compression = ChunkCompression::Unknown;
		// The Adler-32 checksum of the decompressed data (seed 0).
		std::uint32_t adler32 = 0;
		// The CRC-32 checksum reported by the compression container.
		std::uint32_t crc32 = 0;
	};

	// Chunk transformation helpers.
	class ChunkTransformer
	{
	public:
		// Decrypts a chunk with the 32 byte depot key and decompresses it.
		// `expectedUncompressedSize` and `expectedAdler32` are optional: when
		// expectedUncompressedSize is non-zero the decompressed size must
		// match; when `verifyChecksum` is true the Adler-32 checksum must
		// match `expectedAdler32`.
		static bool Transform(
			const std::uint8_t* encryptedData,
			std::size_t encryptedSize,
			const std::uint8_t* depotKey,
			std::size_t depotKeySize,
			std::size_t expectedUncompressedSize,
			std::uint32_t expectedAdler32,
			bool verifyChecksum,
			TransformedChunk& result,
			std::string* error);

		// Detects the compression container of an already decrypted payload.
		static ChunkCompression DetectCompression(const std::uint8_t* data, std::size_t size);

		// Computes the Adler-32 checksum with a zero seed.
		static std::uint32_t Adler32(const std::uint8_t* data, std::size_t size);
	};
} // namespace NS::Steam
