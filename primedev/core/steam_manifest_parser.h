#pragma once

// Parser for Steam depot manifests.
//
// Supports the modern protobuf container format (payload / metadata /
// signature / end-of-manifest sections) and the legacy binary v4 format.

#include <cstdint>
#include <string>
#include <vector>

namespace NS::Steam
{
	// A single chunk referenced by a manifest file.
	struct ManifestChunk
	{
		// SHA-1 chunk id (20 bytes).
		std::vector<std::uint8_t> sha;
		// Adler-32 checksum of the decompressed chunk (seed 0).
		std::uint32_t checksum = 0;
		// Offset of the chunk within the decompressed file.
		std::uint64_t offset = 0;
		// Compressed (on disk) length.
		std::uint32_t compressedSize = 0;
		// Decompressed length.
		std::uint32_t uncompressedSize = 0;
	};

	// A single file in a depot manifest.
	struct ManifestFile
	{
		std::string fileName;
		std::vector<std::uint8_t> fileNameHash;
		std::vector<std::uint8_t> fileHash;
		std::uint32_t flags = 0;
		std::uint64_t totalSize = 0;
		std::string linkTarget;
		std::vector<ManifestChunk> chunks;
	};

	// A parsed depot manifest.
	struct DepotManifest
	{
		std::uint32_t depotId = 0;
		std::uint64_t manifestGid = 0;
		std::uint32_t creationTime = 0;
		bool filenamesEncrypted = false;
		std::uint64_t totalUncompressedSize = 0;
		std::uint64_t totalCompressedSize = 0;
		std::uint32_t uniqueChunks = 0;
		std::uint32_t encryptedCrc = 0;
		std::uint32_t clearCrc = 0;
		std::vector<ManifestFile> files;

		// Every unique chunk referenced by the manifest, keyed by SHA-1.
		std::vector<ManifestChunk> allChunks;
	};

	// Depot manifest parsing.
	class ManifestParser
	{
	public:
		// Parses a depot manifest. Returns false and fills `error` when the
		// manifest is malformed or unsupported.
		static bool Parse(const std::uint8_t* data, std::size_t size, DepotManifest& manifest, std::string* error);

		// Decrypts the file names in the manifest using the 32 byte depot key.
		// The decryption is AES-256-ECB (16 byte IV) followed by AES-256-CBC
		// with PKCS#7 padding; the trailing NUL is stripped.
		static bool DecryptFileNames(DepotManifest& manifest, const std::uint8_t* depotKey, std::size_t depotKeySize, std::string* error);

		// Converts a chunk SHA-1 into its lower case hex representation.
		static std::string ChunkShaToHex(const std::uint8_t* sha, std::size_t size);
	};
} // namespace NS::Steam
