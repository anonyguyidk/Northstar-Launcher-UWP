#include "steam_manifest_parser.h"

#include "steam_crypto.h"
#include "steam_protobuf.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace NS::Steam
{
	namespace
	{
		inline constexpr std::uint32_t kProtobufPayloadMagic = 0x71F617D0u;
		inline constexpr std::uint32_t kProtobufMetadataMagic = 0x1F4812BEu;
		inline constexpr std::uint32_t kProtobufSignatureMagic = 0x1B81B817u;
		inline constexpr std::uint32_t kProtobufEndOfManifestMagic = 0x32C415ABu;
		inline constexpr std::uint32_t kLegacyBinaryMagic = 0x16349781u;

		std::uint32_t ReadUint32(const std::uint8_t* data)
		{
			return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U) |
				   (static_cast<std::uint32_t>(data[2]) << 16U) | (static_cast<std::uint32_t>(data[3]) << 24U);
		}

		std::uint64_t ReadUint64(const std::uint8_t* data)
		{
			std::uint64_t value = 0;
			for (int index = 0; index < 8; ++index)
				value |= static_cast<std::uint64_t>(data[index]) << (index * 8);
			return value;
		}

		// Collects the unique chunks referenced by the manifest.
		void CollectUniqueChunks(DepotManifest& manifest)
		{
			std::set<std::vector<std::uint8_t>> seen;
			manifest.allChunks.clear();
			for (const ManifestFile& file : manifest.files)
			{
				for (const ManifestChunk& chunk : file.chunks)
				{
					if (!seen.insert(chunk.sha).second)
						continue;
					manifest.allChunks.push_back(chunk);
				}
			}
		}

		// ------------------------------------------------------------------
		// Protobuf payload (ContentManifestPayload).
		// ------------------------------------------------------------------
		bool ParsePayload(const std::uint8_t* data, std::size_t size, DepotManifest& manifest, std::string* error)
		{
			Protobuf::Reader reader(data, size);
			std::uint32_t field = 0;
			Protobuf::WireType wireType = Protobuf::WireType::Varint;
			while (reader.ReadField(field, wireType))
			{
				if (field == 1 && wireType == Protobuf::WireType::LengthDelimited)
				{
					std::vector<std::uint8_t> mapping;
					if (!reader.ReadBytes(mapping))
					{
						if (error)
							*error = "Truncated manifest file mapping";
						return false;
					}

					ManifestFile file;
					Protobuf::Reader mappingReader(mapping.data(), mapping.size());
					std::uint32_t mappingField = 0;
					Protobuf::WireType mappingWireType = Protobuf::WireType::Varint;
					while (mappingReader.ReadField(mappingField, mappingWireType))
					{
						switch (mappingField)
						{
						case 1:
							if (mappingWireType == Protobuf::WireType::LengthDelimited)
							{
								std::string name;
								if (!mappingReader.ReadString(name))
									return false;
								file.fileName = std::move(name);
							}
							else if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						case 2:
							if (mappingWireType == Protobuf::WireType::Varint)
							{
								std::uint64_t value = 0;
								mappingReader.ReadVarint(value);
								file.totalSize = value;
							}
							else if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						case 3:
							if (mappingWireType == Protobuf::WireType::Varint)
							{
								std::uint64_t value = 0;
								mappingReader.ReadVarint(value);
								file.flags = static_cast<std::uint32_t>(value);
							}
							else if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						case 4:
							if (mappingWireType == Protobuf::WireType::LengthDelimited)
							{
								if (!mappingReader.ReadBytes(file.fileNameHash))
									return false;
							}
							else if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						case 5:
							if (mappingWireType == Protobuf::WireType::LengthDelimited)
							{
								if (!mappingReader.ReadBytes(file.fileHash))
									return false;
							}
							else if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						case 6:
							if (mappingWireType == Protobuf::WireType::LengthDelimited)
							{
								std::vector<std::uint8_t> chunkData;
								if (!mappingReader.ReadBytes(chunkData))
									return false;

								ManifestChunk chunk;
								Protobuf::Reader chunkReader(chunkData.data(), chunkData.size());
								std::uint32_t chunkField = 0;
								Protobuf::WireType chunkWireType = Protobuf::WireType::Varint;
								while (chunkReader.ReadField(chunkField, chunkWireType))
								{
									switch (chunkField)
									{
									case 1:
										if (chunkWireType == Protobuf::WireType::LengthDelimited)
										{
											if (!chunkReader.ReadBytes(chunk.sha))
												return false;
										}
										else if (!chunkReader.SkipField(chunkWireType))
											return false;
										break;
									case 2:
										// The chunk CRC is a fixed32, not a varint.
										if (chunkWireType == Protobuf::WireType::Fixed32)
										{
											std::uint32_t value = 0;
											chunkReader.ReadFixed32(value);
											chunk.checksum = value;
										}
										else if (!chunkReader.SkipField(chunkWireType))
											return false;
										break;
									case 3:
										if (chunkWireType == Protobuf::WireType::Varint)
										{
											std::uint64_t value = 0;
											chunkReader.ReadVarint(value);
											chunk.offset = value;
										}
										else if (!chunkReader.SkipField(chunkWireType))
											return false;
										break;
									case 4:
										if (chunkWireType == Protobuf::WireType::Varint)
										{
											std::uint64_t value = 0;
											chunkReader.ReadVarint(value);
											chunk.uncompressedSize = static_cast<std::uint32_t>(value);
										}
										else if (!chunkReader.SkipField(chunkWireType))
											return false;
										break;
									case 5:
										if (chunkWireType == Protobuf::WireType::Varint)
										{
											std::uint64_t value = 0;
											chunkReader.ReadVarint(value);
											chunk.compressedSize = static_cast<std::uint32_t>(value);
										}
										else if (!chunkReader.SkipField(chunkWireType))
											return false;
										break;
									default:
										if (!chunkReader.SkipField(chunkWireType))
											return false;
										break;
									}
								}
								file.chunks.push_back(std::move(chunk));
							}
							else if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						case 7:
							if (mappingWireType == Protobuf::WireType::LengthDelimited)
							{
								std::string target;
								if (!mappingReader.ReadString(target))
									return false;
								file.linkTarget = std::move(target);
							}
							else if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						default:
							if (!mappingReader.SkipField(mappingWireType))
								return false;
							break;
						}
					}

					manifest.files.push_back(std::move(file));
				}
				else if (!reader.SkipField(wireType))
				{
					if (error)
						*error = "Malformed manifest payload";
					return false;
				}
			}
			return true;
		}

		// ------------------------------------------------------------------
		// Protobuf metadata (ContentManifestMetadata).
		// ------------------------------------------------------------------
		bool ParseMetadata(const std::uint8_t* data, std::size_t size, DepotManifest& manifest, std::string* /*error*/)
		{
			Protobuf::Reader reader(data, size);
			std::uint32_t field = 0;
			Protobuf::WireType wireType = Protobuf::WireType::Varint;
			while (reader.ReadField(field, wireType))
			{
				switch (field)
				{
				case 1:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.depotId = static_cast<std::uint32_t>(value);
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 2:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.manifestGid = value;
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 3:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.creationTime = static_cast<std::uint32_t>(value);
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 4:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.filenamesEncrypted = (value != 0);
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 5:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.totalUncompressedSize = value;
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 6:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.totalCompressedSize = value;
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 7:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.uniqueChunks = static_cast<std::uint32_t>(value);
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 8:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.encryptedCrc = static_cast<std::uint32_t>(value);
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				case 9:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						reader.ReadVarint(value);
						manifest.clearCrc = static_cast<std::uint32_t>(value);
					}
					else if (!reader.SkipField(wireType))
						return false;
					break;
				default:
					if (!reader.SkipField(wireType))
						return false;
					break;
				}
			}
			return true;
		}

		// ------------------------------------------------------------------
		// Legacy binary v4 manifest.
		// ------------------------------------------------------------------
		bool ParseLegacyBinary(
			const std::uint8_t* data, std::size_t size, std::size_t& offset, DepotManifest& manifest, std::string* error)
		{
			auto require = [&](std::size_t count) -> bool {
				if (offset + count > size)
				{
					if (error)
						*error = "Truncated legacy depot manifest";
					return false;
				}
				return true;
			};

			if (!require(4))
				return false;
			const std::uint32_t version = ReadUint32(data + offset);
			offset += 4;
			if (version != 4)
			{
				if (error)
					*error = "Unsupported legacy depot manifest version " + std::to_string(version);
				return false;
			}

			if (!require(4))
				return false;
			manifest.depotId = ReadUint32(data + offset);
			offset += 4;

			if (!require(8))
				return false;
			manifest.manifestGid = ReadUint64(data + offset);
			offset += 8;

			if (!require(4))
				return false;
			manifest.creationTime = ReadUint32(data + offset);
			offset += 4;

			if (!require(4))
				return false;
			manifest.filenamesEncrypted = (ReadUint32(data + offset) != 0);
			offset += 4;

			if (!require(8))
				return false;
			manifest.totalUncompressedSize = ReadUint64(data + offset);
			offset += 8;

			if (!require(8))
				return false;
			manifest.totalCompressedSize = ReadUint64(data + offset);
			offset += 8;

			if (!require(4))
				return false;
			const std::uint32_t chunkCount = ReadUint32(data + offset);
			offset += 4;

			if (!require(4))
				return false;
			const std::uint32_t fileEntryCount = ReadUint32(data + offset);
			offset += 4;

			if (!require(4))
				return false;
			const std::uint32_t fileMappingSize = ReadUint32(data + offset);
			offset += 4;

			if (!require(4))
				return false;
			manifest.encryptedCrc = ReadUint32(data + offset);
			offset += 4;

			if (!require(4))
				return false;
			manifest.clearCrc = ReadUint32(data + offset);
			offset += 4;

			if (!require(4))
				return false;
			const std::uint32_t flags = ReadUint32(data + offset);
			offset += 4;
			(void)flags;

			const std::size_t mappingEnd = offset + fileMappingSize;
			if (mappingEnd > size)
			{
				if (error)
					*error = "Legacy depot manifest file mapping exceeds the manifest";
				return false;
			}

			for (std::uint32_t fileIndex = 0; fileIndex < fileEntryCount; ++fileIndex)
			{
				ManifestFile file;

				// Null terminated UTF-8 file name.
				std::string name;
				while (offset < size && data[offset] != 0)
					name.push_back(static_cast<char>(data[offset++]));
				if (offset >= size)
				{
					if (error)
						*error = "Truncated legacy depot manifest file name";
					return false;
				}
				++offset; // consume the NUL
				file.fileName = std::move(name);

				if (!require(8))
					return false;
				file.totalSize = ReadUint64(data + offset);
				offset += 8;

				if (!require(4))
					return false;
				file.flags = ReadUint32(data + offset);
				offset += 4;

				if (!require(20))
					return false;
				file.fileHash.assign(data + offset, data + offset + 20);
				offset += 20;

				if (!require(20))
					return false;
				file.fileNameHash.assign(data + offset, data + offset + 20);
				offset += 20;

				if (!require(4))
					return false;
				const std::uint32_t numChunks = ReadUint32(data + offset);
				offset += 4;

				for (std::uint32_t chunkIndex = 0; chunkIndex < numChunks; ++chunkIndex)
				{
					ManifestChunk chunk;
					if (!require(20))
						return false;
					chunk.sha.assign(data + offset, data + offset + 20);
					offset += 20;

					if (!require(4))
						return false;
					chunk.checksum = ReadUint32(data + offset);
					offset += 4;

					if (!require(8))
						return false;
					chunk.offset = ReadUint64(data + offset);
					offset += 8;

					if (!require(4))
						return false;
					chunk.uncompressedSize = ReadUint32(data + offset);
					offset += 4;

					if (!require(4))
						return false;
					chunk.compressedSize = ReadUint32(data + offset);
					offset += 4;

					file.chunks.push_back(std::move(chunk));
				}

				manifest.files.push_back(std::move(file));
			}

			offset = mappingEnd;
			(void)chunkCount;
			return true;
		}

		// Decrypts a single base64 encoded, encrypted file name.
		bool DecryptFileName(
			const std::string& encryptedName,
			const std::uint8_t* depotKey,
			std::string& decrypted,
			std::string* error)
		{
			std::vector<std::uint8_t> encoded;
			if (!Crypto::Base64Decode(encryptedName, encoded))
			{
				if (error)
					*error = "Failed to base64 decode an encrypted file name";
				return false;
			}
			if (encoded.size() < Crypto::kAesBlockSize * 2)
			{
				if (error)
					*error = "Encrypted file name is too short";
				return false;
			}

			std::uint8_t iv[Crypto::kAesBlockSize];
			if (!Crypto::Aes256EcbDecrypt(depotKey, encoded.data(), iv))
			{
				if (error)
					*error = "Failed to decrypt the file name IV";
				return false;
			}

			std::vector<std::uint8_t> plainText;
			if (!Crypto::Aes256CbcDecryptPkcs7(
					depotKey, iv, encoded.data() + Crypto::kAesBlockSize, encoded.size() - Crypto::kAesBlockSize, plainText, error))
			{
				return false;
			}

			// Strip the trailing NUL byte.
			if (!plainText.empty() && plainText.back() == 0)
				plainText.pop_back();

			decrypted.assign(plainText.begin(), plainText.end());
			return true;
		}
	} // namespace

	bool ManifestParser::Parse(const std::uint8_t* data, std::size_t size, DepotManifest& manifest, std::string* error)
	{
		manifest = DepotManifest {};
		if (!data || size < 4)
		{
			if (error)
				*error = "Depot manifest is empty";
			return false;
		}

		std::size_t offset = 0;
		std::vector<std::uint8_t> payload;
		std::vector<std::uint8_t> metadata;
		bool sawPayload = false;
		bool sawMetadata = false;
		bool sawSignature = false;

		while (offset + 4 <= size)
		{
			const std::uint32_t magic = ReadUint32(data + offset);
			offset += 4;

			if (magic == kProtobufEndOfManifestMagic)
				break;

			if (magic == kLegacyBinaryMagic)
			{
				if (!ParseLegacyBinary(data, size, offset, manifest, error))
					return false;
				// The legacy format ends with a repeated magic marker.
				if (offset + 4 <= size && ReadUint32(data + offset) == kLegacyBinaryMagic)
					offset += 4;
				CollectUniqueChunks(manifest);
				return true;
			}

			if (offset + 4 > size)
			{
				if (error)
					*error = "Truncated depot manifest section";
				return false;
			}
			const std::uint32_t sectionSize = ReadUint32(data + offset);
			offset += 4;
			if (sectionSize > size - offset)
			{
				if (error)
					*error = "Depot manifest section exceeds the manifest size";
				return false;
			}

			const std::uint8_t* sectionData = data + offset;
			if (magic == kProtobufPayloadMagic)
			{
				payload.assign(sectionData, sectionData + sectionSize);
				sawPayload = true;
			}
			else if (magic == kProtobufMetadataMagic)
			{
				metadata.assign(sectionData, sectionData + sectionSize);
				sawMetadata = true;
			}
			else if (magic == kProtobufSignatureMagic)
			{
				sawSignature = true;
			}
			else
			{
				if (error)
					*error = "Unrecognized depot manifest magic 0x" + std::to_string(magic);
				return false;
			}

			offset += sectionSize;
		}

		if (!sawPayload || !sawMetadata || !sawSignature)
		{
			if (error)
				*error = "Depot manifest is missing one or more required sections";
			return false;
		}

		if (!ParseMetadata(metadata.data(), metadata.size(), manifest, error))
			return false;
		if (!ParsePayload(payload.data(), payload.size(), manifest, error))
			return false;

		CollectUniqueChunks(manifest);
		return true;
	}

	bool ManifestParser::DecryptFileNames(DepotManifest& manifest, const std::uint8_t* depotKey, std::size_t depotKeySize, std::string* error)
	{
		if (!manifest.filenamesEncrypted)
			return true;

		if (!depotKey || depotKeySize != Crypto::kAesKeySize)
		{
			if (error)
				*error = "A 32 byte depot key is required to decrypt the file names";
			return false;
		}

		for (ManifestFile& file : manifest.files)
		{
			std::string decrypted;
			if (!DecryptFileName(file.fileName, depotKey, decrypted, error))
				return false;
			file.fileName = std::move(decrypted);

			if (!file.linkTarget.empty())
			{
				if (!DecryptFileName(file.linkTarget, depotKey, decrypted, error))
					return false;
				file.linkTarget = std::move(decrypted);
			}
		}

		manifest.filenamesEncrypted = false;
		return true;
	}

	std::string ManifestParser::ChunkShaToHex(const std::uint8_t* sha, std::size_t size)
	{
		static const char kDigits[] = "0123456789abcdef";
		std::string output;
		output.reserve(size * 2);
		for (std::size_t index = 0; index < size; ++index)
		{
			output.push_back(kDigits[(sha[index] >> 4U) & 0x0fu]);
			output.push_back(kDigits[sha[index] & 0x0fu]);
		}
		return output;
	}

} // namespace NS::Steam
