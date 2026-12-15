#include "steam_deflate.h"

#include <algorithm>
#include <cstring>

namespace NS::Steam::Deflate
{
	namespace
	{
		struct BitReader
		{
			const std::uint8_t* data = nullptr;
			std::size_t size = 0;
			std::size_t bytePos = 0;
			std::uint32_t bitBuffer = 0;
			int bitCount = 0;

			int GetBit()
			{
				if (bitCount == 0)
				{
					if (bytePos >= size)
						return -1;
					bitBuffer = data[bytePos++];
					bitCount = 8;
				}
				const int bit = static_cast<int>(bitBuffer & 1u);
				bitBuffer >>= 1U;
				--bitCount;
				return bit;
			}

			int GetBits(int count)
			{
				int value = 0;
				for (int index = 0; index < count; ++index)
				{
					const int bit = GetBit();
					if (bit < 0)
						return -1;
					value |= bit << index;
				}
				return value;
			}

			void AlignToByte()
			{
				bitCount = 0;
				bitBuffer = 0;
			}
		};

		struct HuffmanTable
		{
			std::vector<int> counts;
			std::vector<int> symbols;

			void Build(const std::uint8_t* lengths, std::size_t count)
			{
				counts.assign(16, 0);
				for (std::size_t index = 0; index < count; ++index)
					counts[lengths[index]]++;
				counts[0] = 0;

				std::vector<int> offsets(16, 0);
				for (int index = 1; index < 16; ++index)
					offsets[index] = offsets[index - 1] + counts[index - 1];

				symbols.assign(count, 0);
				for (std::size_t index = 0; index < count; ++index)
				{
					if (lengths[index] != 0)
						symbols[static_cast<std::size_t>(offsets[lengths[index]]++)] = static_cast<int>(index);
				}
			}

			int Decode(BitReader& reader) const
			{
				int code = 0;
				int first = 0;
				int index = 0;
				for (int length = 1; length < 16; ++length)
				{
					const int bit = reader.GetBit();
					if (bit < 0)
						return -1;
					code |= bit;
					const int count = counts[static_cast<std::size_t>(length)];
					if (code - first < count)
						return symbols[static_cast<std::size_t>(index + (code - first))];
					index += count;
					first = (first + count) << 1;
					code <<= 1;
				}
				return -1;
			}
		};

		bool InflateBlocks(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& output, std::string* error)
		{
			static const int kLengthBase[29] = {3,	4,	5,	6,	7,	8,	9,	10, 11,	 13,  15,  17,	19,	 23, 27,
												31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
			static const int kLengthExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1,
    2, 2, 2, 2,
    3, 3, 3, 3,
    4, 4, 4, 4,
    5, 5, 5, 5,
    0
};
			static const int kDistanceBase[30] = {1,   2,	3,	 4,	  5,   7,	 9,	   13,	 17,   25,	 33,   49,	 65,	97,	   129,
												  193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
			static const int kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,	3,	3,	4,	4,	5,	5,	6,
												   6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

			BitReader reader {data, size};
			while (true)
			{
				const int finalBlock = reader.GetBit();
				if (finalBlock < 0)
				{
					if (error)
						*error = "Truncated deflate stream";
					return false;
				}
				const int blockType = reader.GetBits(2);
				if (blockType < 0)
				{
					if (error)
						*error = "Truncated deflate block header";
					return false;
				}

				if (blockType == 0)
				{
					reader.AlignToByte();
					if (reader.bytePos + 4 > reader.size)
					{
						if (error)
							*error = "Truncated stored deflate block";
						return false;
					}
					const std::uint16_t length =
						static_cast<std::uint16_t>(reader.data[reader.bytePos] | (reader.data[reader.bytePos + 1] << 8U));
					const std::uint16_t inverseLength =
						static_cast<std::uint16_t>(reader.data[reader.bytePos + 2] | (reader.data[reader.bytePos + 3] << 8U));
					reader.bytePos += 4;
					if (static_cast<std::uint16_t>(~length) != inverseLength)
					{
						if (error)
							*error = "Corrupt stored deflate block";
						return false;
					}
					if (reader.bytePos + length > reader.size)
					{
						if (error)
							*error = "Truncated stored deflate block data";
						return false;
					}
					output.insert(output.end(), reader.data + reader.bytePos, reader.data + reader.bytePos + length);
					reader.bytePos += length;
				}
				else if (blockType == 1 || blockType == 2)
				{
					HuffmanTable literalTable;
					HuffmanTable distanceTable;
					if (blockType == 1)
					{
						std::uint8_t literalLengths[288];
						for (int index = 0; index < 144; ++index)
							literalLengths[index] = 8;
						for (int index = 144; index < 256; ++index)
							literalLengths[index] = 9;
						for (int index = 256; index < 280; ++index)
							literalLengths[index] = 7;
						for (int index = 280; index < 288; ++index)
							literalLengths[index] = 8;
						literalTable.Build(literalLengths, 288);

						std::uint8_t distanceLengths[30];
						for (int index = 0; index < 30; ++index)
							distanceLengths[index] = 5;
						distanceTable.Build(distanceLengths, 30);
					}
					else
					{
						const int hlit = reader.GetBits(5) + 257;
						const int hdist = reader.GetBits(5) + 1;
						const int hclen = reader.GetBits(4) + 4;
						if (hlit < 0 || hdist < 0 || hclen < 0)
						{
							if (error)
								*error = "Truncated dynamic deflate header";
							return false;
						}

						static const int kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
						std::uint8_t codeLengths[19] {};
						for (int index = 0; index < hclen; ++index)
						{
							const int value = reader.GetBits(3);
							if (value < 0)
							{
								if (error)
									*error = "Truncated deflate code lengths";
								return false;
							}
							codeLengths[kOrder[index]] = static_cast<std::uint8_t>(value);
						}

						HuffmanTable codeLengthTable;
						codeLengthTable.Build(codeLengths, 19);

						std::vector<std::uint8_t> lengths(static_cast<std::size_t>(hlit + hdist), 0);
						std::size_t index = 0;
						while (index < lengths.size())
						{
							const int symbol = codeLengthTable.Decode(reader);
							if (symbol < 0)
							{
								if (error)
									*error = "Corrupt deflate code lengths";
								return false;
							}
							if (symbol < 16)
							{
								lengths[index++] = static_cast<std::uint8_t>(symbol);
							}
							else if (symbol == 16)
							{
								if (index == 0)
								{
									if (error)
										*error = "Corrupt deflate code lengths";
									return false;
								}
								const std::uint8_t previous = lengths[index - 1];
								int repeat = reader.GetBits(2);
								if (repeat < 0)
								{
									if (error)
										*error = "Truncated deflate repeat";
									return false;
								}
								repeat += 3;
								while (repeat-- > 0 && index < lengths.size())
									lengths[index++] = previous;
							}
							else if (symbol == 17)
							{
								int repeat = reader.GetBits(3);
								if (repeat < 0)
								{
									if (error)
										*error = "Truncated deflate repeat";
									return false;
								}
								repeat += 3;
								while (repeat-- > 0 && index < lengths.size())
									lengths[index++] = 0;
							}
							else
							{
								int repeat = reader.GetBits(7);
								if (repeat < 0)
								{
									if (error)
										*error = "Truncated deflate repeat";
									return false;
								}
								repeat += 11;
								while (repeat-- > 0 && index < lengths.size())
									lengths[index++] = 0;
							}
						}

						literalTable.Build(lengths.data(), static_cast<std::size_t>(hlit));
						distanceTable.Build(lengths.data() + hlit, static_cast<std::size_t>(hdist));
					}

					while (true)
					{
						const int symbol = literalTable.Decode(reader);
						if (symbol < 0)
						{
							if (error)
								*error = "Corrupt deflate literal";
							return false;
						}
						if (symbol < 256)
						{
							output.push_back(static_cast<std::uint8_t>(symbol));
							continue;
						}
						if (symbol == 256)
							break;

						const int lengthIndex = symbol - 257;
						if (lengthIndex >= 29)
						{
							if (error)
								*error = "Invalid deflate length symbol";
							return false;
						}
						const int extra = reader.GetBits(kLengthExtra[lengthIndex]);
						if (extra < 0)
						{
							if (error)
								*error = "Truncated deflate length";
							return false;
						}
						const int length = kLengthBase[lengthIndex] + extra;

						const int distanceSymbol = distanceTable.Decode(reader);
						if (distanceSymbol < 0 || distanceSymbol >= 30)
						{
							if (error)
								*error = "Invalid deflate distance symbol";
							return false;
						}
						const int distanceExtra = reader.GetBits(kDistanceExtra[distanceSymbol]);
						if (distanceExtra < 0)
						{
							if (error)
								*error = "Truncated deflate distance";
							return false;
						}
						const int distance = kDistanceBase[distanceSymbol] + distanceExtra;
						if (static_cast<std::size_t>(distance) > output.size())
						{
							if (error)
								*error = "Invalid deflate back-reference: distance=" + std::to_string(distance) +
									" outputBytes=" + std::to_string(output.size()) +
									" length=" + std::to_string(length) +
									" distanceSymbol=" + std::to_string(distanceSymbol);
							return false;
						}

						const std::size_t start = output.size() - static_cast<std::size_t>(distance);
						for (int index = 0; index < length; ++index)
							output.push_back(output[start + static_cast<std::size_t>(index)]);
					}
				}
				else
				{
					if (error)
						*error = "Invalid deflate block type";
					return false;
				}

				if (finalBlock != 0)
					break;
			}
			return true;
		}
	} // namespace

	bool
	Inflate(const std::uint8_t* data, std::size_t size, std::size_t expectedSize, std::vector<std::uint8_t>& output, std::string* error)
	{
		output.clear();
		if (!data || size == 0)
		{
			if (error)
				*error = "Empty deflate stream";
			return false;
		}
		if (expectedSize > 0)
			output.reserve(expectedSize);
		if (!InflateBlocks(data, size, output, error))
			return false;
		if (expectedSize > 0 && output.size() != expectedSize)
		{
			if (error)
				*error = "Deflate stream produced " + std::to_string(output.size()) + " bytes, expected " + std::to_string(expectedSize);
			return false;
		}
		return true;
	}

	bool Gunzip(const std::uint8_t* data, std::size_t size, std::size_t expectedSize, std::vector<std::uint8_t>& output, std::string* error)
	{
		output.clear();
		if (!data || size < 18)
		{
			if (error)
				*error = "gzip payload too short";
			return false;
		}
		if (data[0] != 0x1f || data[1] != 0x8b)
		{
			if (error)
				*error = "Invalid gzip magic";
			return false;
		}
		if (data[2] != 0x08)
		{
			if (error)
				*error = "Unsupported gzip compression method";
			return false;
		}

		const std::uint8_t flags = data[3];
		std::size_t offset = 10;
		const std::size_t gzipDataOffset = offset;
		if ((flags & 0x04u) != 0)
		{
			if (offset + 2 > size)
			{
				if (error)
					*error = "Truncated gzip extra field";
				return false;
			}
			const std::uint16_t extraLength = static_cast<std::uint16_t>(data[offset] | (data[offset + 1] << 8U));
			offset += 2 + extraLength;
		}
		if ((flags & 0x08u) != 0)
		{
			while (offset < size && data[offset] != 0)
				++offset;
			++offset;
		}
		if ((flags & 0x10u) != 0)
		{
			while (offset < size && data[offset] != 0)
				++offset;
			++offset;
		}
		if ((flags & 0x02u) != 0)
			offset += 2;

		if (offset >= size)
		{
			if (error)
				*error = "Truncated gzip stream";
			return false;
		}

		std::string inflateError;
		if (!Inflate(data + offset, size - offset, expectedSize, output, &inflateError))
		{
			if (error)
				*error = inflateError +
					" (compressedBytes=" + std::to_string(size - offset) +
					" gzipDataOffset=" + std::to_string(gzipDataOffset) +
					" expectedBytes=" + std::to_string(expectedSize) + ")";
			return false;
		}
		return true;
	}

} // namespace NS::Steam::Deflate
