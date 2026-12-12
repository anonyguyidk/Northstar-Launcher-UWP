#include "steam_chunk_transform.h"

#include "steam_crypto.h"
#include "steam_lzma.h"
#include "steam_zstd.h"
#include "steam_zip.h"

#include <cstring>

namespace NS::Steam
{
	namespace
	{
		inline constexpr std::uint32_t kVZstdHeader = 0x615A5356u; // "VSZa"
		inline constexpr std::uint32_t kVZipHeader = 0x5A56u; // "VZ"
		inline constexpr std::uint16_t kVZipFooter = 0x767Au; // "zv"
		inline constexpr std::size_t kVZstdHeaderLength = 8; // magic + crc
		inline constexpr std::size_t kVZstdFooterLength = 15; // crc + size + unknown + magic
		inline constexpr std::size_t kVZipHeaderLength = 7; // magic + version + timestamp/crc
		inline constexpr std::size_t kVZipFooterLength = 10; // crc + size + magic

		std::uint32_t ReadUint32(const std::uint8_t* data)
		{
			return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U) |
				   (static_cast<std::uint32_t>(data[2]) << 16U) | (static_cast<std::uint32_t>(data[3]) << 24U);
		}

		std::int32_t ReadInt32(const std::uint8_t* data)
		{
			return static_cast<std::int32_t>(ReadUint32(data));
		}

		std::uint16_t ReadUint16(const std::uint8_t* data)
		{
			return static_cast<std::uint16_t>(data[0] | (data[1] << 8U));
		}

		// Decompresses a VZstd container: [VSZa][crc32][zstd frame][footer].
		bool DecompressVZstd(
			const std::uint8_t* data,
			std::size_t size,
			std::size_t expectedSize,
			std::vector<std::uint8_t>& output,
			std::uint32_t& crc32,
			std::string* error)
		{
			if (size < kVZstdHeaderLength + kVZstdFooterLength)
			{
				if (error)
					*error = "VZstd data is too short";
				return false;
			}
			if (ReadUint32(data) != kVZstdHeader)
			{
				if (error)
					*error = "Expected a VZstd header";
				return false;
			}

			crc32 = ReadUint32(data + 4);
			const std::uint32_t footerCrc = ReadUint32(data + size - kVZstdFooterLength);
			const std::int32_t decompressedSize = ReadInt32(data + size - 11);

			if (data[size - 3] != 'z' || data[size - 2] != 's' || data[size - 1] != 'v')
			{
				if (error)
					*error = "Expected a VZstd footer";
				return false;
			}
			if (decompressedSize < 0)
			{
				if (error)
					*error = "VZstd decompressed size is negative";
				return false;
			}

			const std::size_t payloadSize = size - kVZstdHeaderLength - kVZstdFooterLength;
			const std::size_t target = expectedSize != 0 ? expectedSize : static_cast<std::size_t>(decompressedSize);
			if (!Zstd::Decompress(data + kVZstdHeaderLength, payloadSize, target, output, error))
				return false;

			if (output.size() != static_cast<std::size_t>(decompressedSize))
			{
				if (error)
					*error = "VZstd decompressed size does not match the container";
				return false;
			}
			(void)footerCrc;
			return true;
		}

		// Decompresses a VZip container: [VZ][version][crc][lzma props][lzma stream][crc][size][zv].
		bool DecompressVZip(
			const std::uint8_t* data,
			std::size_t size,
			std::size_t expectedSize,
			std::vector<std::uint8_t>& output,
			std::uint32_t& crc32,
			std::string* error)
		{
			if (size < kVZipHeaderLength + 5 + kVZipFooterLength)
			{
				if (error)
					*error = "VZip data is too short";
				return false;
			}
			if (ReadUint16(data) != kVZipHeader)
			{
				if (error)
					*error = "Expected a VZip header";
				return false;
			}
			if (data[2] != 'a')
			{
				if (error)
					*error = "Expected VZip version 'a'";
				return false;
			}

			const std::uint8_t* footer = data + size - kVZipFooterLength;
			crc32 = ReadUint32(footer);
			const std::int32_t decompressedSize = ReadInt32(footer + 4);
			if (ReadUint16(footer + 8) != kVZipFooter)
			{
				if (error)
					*error = "Expected a VZip footer";
				return false;
			}
			if (decompressedSize < 0)
			{
				if (error)
					*error = "VZip decompressed size is negative";
				return false;
			}

			// The LZMA properties are 5 bytes: 1 byte lc/lp/pb + 4 byte
			// dictionary size.
			const std::uint8_t* properties = data + kVZipHeaderLength;
			const std::uint8_t* compressed = properties + 5;
			const std::size_t compressedSize = size - kVZipHeaderLength - 5 - kVZipFooterLength;

			const std::size_t target = expectedSize != 0 ? expectedSize : static_cast<std::size_t>(decompressedSize);
			if (!Lzma::Decode(properties, 5, compressed, compressedSize, target, output, error))
				return false;

			if (output.size() != static_cast<std::size_t>(decompressedSize))
			{
				if (error)
					*error = "VZip decompressed size does not match the container";
				return false;
			}
			return true;
		}
	} // namespace

	ChunkCompression ChunkTransformer::DetectCompression(const std::uint8_t* data, std::size_t size)
	{
		if (!data || size < 4)
			return ChunkCompression::Unknown;
		if (data[0] == 'V' && data[1] == 'S' && data[2] == 'Z' && data[3] == 'a')
			return ChunkCompression::Zstd;
		if (data[0] == 'V' && data[1] == 'Z' && data[2] == 'a')
			return ChunkCompression::Lzma;
		if (data[0] == 'P' && data[1] == 'K')
			return ChunkCompression::Zip;
		return ChunkCompression::Unknown;
	}

	std::uint32_t ChunkTransformer::Adler32(const std::uint8_t* data, std::size_t size)
	{
		return Crypto::Adler32Seed0(data, size);
	}

	bool ChunkTransformer::Transform(
		const std::uint8_t* encryptedData,
		std::size_t encryptedSize,
		const std::uint8_t* depotKey,
		std::size_t depotKeySize,
		std::size_t expectedUncompressedSize,
		std::uint32_t expectedAdler32,
		bool verifyChecksum,
		TransformedChunk& result,
		std::string* error)
	{
		result = TransformedChunk {};
		if (!encryptedData || !depotKey)
		{
			if (error)
				*error = "Invalid depot chunk parameters";
			return false;
		}
		if (depotKeySize != Crypto::kAesKeySize)
		{
			if (error)
				*error = "A 32 byte depot key is required to decrypt chunks";
			return false;
		}
		if (encryptedSize < Crypto::kAesBlockSize * 2)
		{
			if (error)
				*error = "Depot chunk is too short";
			return false;
		}

		// The first 16 bytes are the AES-256-ECB encrypted IV.
		std::uint8_t iv[Crypto::kAesBlockSize];
		if (!Crypto::Aes256EcbDecrypt(depotKey, encryptedData, iv))
		{
			if (error)
				*error = "Failed to decrypt the depot chunk IV";
			return false;
		}

		std::vector<std::uint8_t> decrypted;
		if (!Crypto::Aes256CbcDecryptPkcs7(
				depotKey, iv, encryptedData + Crypto::kAesBlockSize, encryptedSize - Crypto::kAesBlockSize, decrypted, error))
		{
			return false;
		}

		result.compression = DetectCompression(decrypted.data(), decrypted.size());
		switch (result.compression)
		{
		case ChunkCompression::Zstd:
			if (!DecompressVZstd(decrypted.data(), decrypted.size(), expectedUncompressedSize, result.data, result.crc32, error))
				return false;
			break;
		case ChunkCompression::Lzma:
			if (!DecompressVZip(decrypted.data(), decrypted.size(), expectedUncompressedSize, result.data, result.crc32, error))
				return false;
			break;
		case ChunkCompression::Zip:
		{
			std::uint32_t crc32 = 0;
			if (!Zip::ExtractSingleEntry(decrypted.data(), decrypted.size(), result.data, crc32, error))
				return false;
			result.crc32 = crc32;
			break;
		}
		case ChunkCompression::Unknown:
		default:
			if (error)
				*error = "Unexpected depot chunk compression";
			return false;
		}

		if (expectedUncompressedSize != 0 && result.data.size() != expectedUncompressedSize)
		{
			if (error)
				*error = "Depot chunk decompressed to " + std::to_string(result.data.size()) + " bytes, expected " +
						 std::to_string(expectedUncompressedSize);
			return false;
		}

		result.adler32 = Adler32(result.data.data(), result.data.size());
		if (verifyChecksum && result.adler32 != expectedAdler32)
		{
			if (error)
				*error = "Depot chunk checksum mismatch (corrupt data or wrong depot key)";
			return false;
		}
		return true;
	}

} // namespace NS::Steam
