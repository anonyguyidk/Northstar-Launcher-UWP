#include "steam_zip.h"

#include "steam_deflate.h"

#include <cstring>

namespace NS::Steam::Zip
{
	namespace
	{
		std::uint16_t ReadUint16(const std::uint8_t* data)
		{
			return static_cast<std::uint16_t>(data[0] | (data[1] << 8U));
		}

		std::uint32_t ReadUint32(const std::uint8_t* data)
		{
			return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U) |
				   (static_cast<std::uint32_t>(data[2]) << 16U) | (static_cast<std::uint32_t>(data[3]) << 24U);
		}
	} // namespace

	bool ExtractSingleEntry(
		const std::uint8_t* data,
		std::size_t size,
		std::vector<std::uint8_t>& output,
		std::uint32_t& crc32,
		std::string* error)
	{
		output.clear();
		crc32 = 0;
		if (!data || size < 22)
		{
			if (error)
				*error = "ZIP archive is too short";
			return false;
		}

		// Locate the local file header. Depot chunks always start with it.
		std::size_t header = SIZE_MAX;
		for (std::size_t pos = 0; pos + 4 <= size; ++pos)
		{
			if (ReadUint32(data + pos) == 0x04034b50u)
			{
				header = pos;
				break;
			}
		}

		if (header == SIZE_MAX)
		{
			if (error)
				*error = "ZIP archive has no local file header";
			return false;
		}
		if (header + 30 > size)
		{
			if (error)
				*error = "Truncated ZIP local file header";
			return false;
		}

		const std::uint16_t method = ReadUint16(data + header + 8);
		crc32 = ReadUint32(data + header + 14);
		const std::uint32_t compressedSize = ReadUint32(data + header + 18);
		const std::uint32_t uncompressedSize = ReadUint32(data + header + 22);
		const std::uint16_t nameLength = ReadUint16(data + header + 26);
		const std::uint16_t extraLength = ReadUint16(data + header + 28);

		const std::size_t dataOffset = header + 30 + nameLength + extraLength;
		if (dataOffset > size || compressedSize > size - dataOffset)
		{
			if (error)
				*error = "Truncated ZIP entry data";
			return false;
		}

		if (method == 0)
		{
			output.assign(data + dataOffset, data + dataOffset + compressedSize);
		}
		else if (method == 8)
		{
			if (!Deflate::Inflate(data + dataOffset, compressedSize, uncompressedSize, output, error))
				return false;
		}
		else
		{
			if (error)
				*error = "Unsupported ZIP compression method " + std::to_string(method);
			return false;
		}

		if (uncompressedSize != 0 && output.size() != uncompressedSize)
		{
			if (error)
				*error = "ZIP entry decompressed to an unexpected size";
			return false;
		}
		return true;
	}

} // namespace NS::Steam::Zip
