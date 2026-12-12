#include "steam_zstd.h"

#include <algorithm>
#include <cstring>

namespace NS::Steam::Zstd
{
	namespace
	{
		// ------------------------------------------------------------------
		// Constants from zstd's `lib/common/zstd_internal.h` and
		// `lib/decompress/zstd_decompress_internal.h`.
		// ------------------------------------------------------------------
		inline constexpr std::uint32_t kZstdMagic = 0xFD2FB528u;
		inline constexpr std::uint32_t kSkippableMask = 0xFFFFFFF0u;
		inline constexpr std::uint32_t kSkippableStart = 0x184D2A50u;

		inline constexpr std::size_t kBlockHeaderSize = 3;
		inline constexpr std::size_t kBlockSizeMax = 128 * 1024;

		inline constexpr std::size_t kMaxLL = 35;
		inline constexpr std::size_t kMaxML = 52;
		inline constexpr std::size_t kMaxOff = 31;
		inline constexpr std::size_t kDefaultMaxOff = 28;

		inline constexpr std::size_t kLLFseLog = 9;
		inline constexpr std::size_t kMLFseLog = 9;
		inline constexpr std::size_t kOffFseLog = 8;
		inline constexpr std::size_t kMaxFseLog = 9;
		inline constexpr std::size_t kFseMinTableLog = 5;

		inline constexpr std::size_t kHufTableLogMax = 12;
		inline constexpr std::size_t kHufSymbolValueMax = 255;

		inline constexpr std::size_t kMinLiteralsFor4Streams = 6;

		// The literal / match / offset code tables.
		const std::uint8_t kLLBits[kMaxLL + 1] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  1,  1,
												  1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
		const std::int16_t kLLDefaultNorm[kMaxLL + 1] = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1,  1,  2,  2,
														 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
		const std::uint32_t kLLBase[kMaxLL + 1] = {0,  1,  2,	 3,		4,	   5,	  6,	 7,		 8,		 9,		 10,	 11,
												   12, 13, 14,	 15,	16,	   18,	  20,	 22,	 24,	 28,	 32,	 40,
												   48, 64, 0x80, 0x100, 0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000, 0x10000};

		const std::uint8_t kMLBits[kMaxML + 1] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  0, 0,
												  0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
		const std::int16_t kMLDefaultNorm[kMaxML + 1] = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1,  1,  1,  1,  1,  1,  1, 1,
														 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  1,  1,  1,  1,  1,  1, 1,
														 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
		const std::uint32_t kMLBase[kMaxML + 1] = {3,  4,	 5,		6,	   7,	  8,	 9,		 10,	 11,	 12,	 13,	 14, 15, 16,
												   17, 18,	 19,	20,	   21,	  22,	 23,	 24,	 25,	 26,	 27,	 28, 29, 30,
												   31, 32,	 33,	34,	   35,	  37,	 39,	 41,	 43,	 47,	 51,	 59, 67, 83,
												   99, 0x83, 0x103, 0x203, 0x403, 0x803, 0x1003, 0x2003, 0x4003, 0x8003, 0x10003};

		const std::uint8_t kOffBits[kMaxOff + 1] = {0,	1,	2,	3,	4,	5,	6,	7,	8,	9,	10, 11, 12, 13, 14, 15,
													16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
		const std::int16_t kOffDefaultNorm[kDefaultMaxOff + 1] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1,	 1,	 1,	 1,	 1, 1,
																  1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};
		const std::uint32_t kOffBase[kMaxOff + 1] = {
			0,		  1,		1,		  5,		 0xD,		0x1D,	   0x3D,	  0x7D,		  0xFD,		  0x1FD,	 0x3FD,
			0x7FD,	  0xFFD,	0x1FFD,	  0x3FFD,	 0x7FFD,	0xFFFD,	   0x1FFFD,	  0x3FFFD,	  0x7FFFD,	  0xFFFFD,	 0x1FFFFD,
			0x3FFFFD, 0x7FFFFD, 0xFFFFFD, 0x1FFFFFD, 0x3FFFFFD, 0x7FFFFFD, 0xFFFFFFD, 0x1FFFFFFD, 0x3FFFFFFD, 0x7FFFFFFD};

		inline std::uint32_t ReadUint32(const std::uint8_t* data)
		{
			return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U) |
				   (static_cast<std::uint32_t>(data[2]) << 16U) | (static_cast<std::uint32_t>(data[3]) << 24U);
		}

		inline std::uint32_t ReadUint24(const std::uint8_t* data)
		{
			return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U) |
				   (static_cast<std::uint32_t>(data[2]) << 16U);
		}

		inline std::uint16_t ReadUint16(const std::uint8_t* data)
		{
			return static_cast<std::uint16_t>(data[0] | (data[1] << 8U));
		}

		inline std::uint32_t HighBit32(std::uint32_t value)
		{
			// Returns the index of the most significant set bit, or 0 for 0.
			std::uint32_t result = 0;
			while (value > 1)
			{
				value >>= 1U;
				++result;
			}
			return result;
		}

		inline std::uint32_t CountTrailingZeros32(std::uint32_t value)
		{
			if (value == 0)
				return 32;
			return HighBit32(value & (~value + 1U));
		}

		// ------------------------------------------------------------------
		// A backwards reading bit stream, matching zstd's BIT_DStream_t.
		//
		// zstd writes bit streams backwards: the first symbol is at the end of
		// the buffer and the last one at the start. The final byte carries a
		// "1" end marker bit, so the number of valid bits in it is derived from
		// its highest set bit.
		// ------------------------------------------------------------------
		class BitStream
		{
		public:
			enum class Status
			{
				Unfinished,
				EndOfBuffer,
				Completed,
				Overflow,
			};

			bool Init(const std::uint8_t* data, std::size_t size)
			{
				data_ = data;
				size_ = size;
				bitsConsumed_ = 0;
				overflow_ = false;
				completed_ = false;
				if (size == 0)
					return false;

				const std::uint8_t lastByte = data[size - 1];
				if (lastByte == 0)
					return false; // the end mark is missing

				if (size >= 8)
				{
					ptr_ = data + size - 8;
					container_ = ReadUint64(ptr_);
					bitsConsumed_ = 8U - HighBit32(lastByte);
				}
				else
				{
					// The buffer is shorter than the container: the bits are
					// loaded into the high end of the container and the unused
					// low bytes are counted as consumed.
					ptr_ = data;
					container_ = 0;
					for (std::size_t index = 0; index < size; ++index)
						container_ |= static_cast<std::uint64_t>(data[index]) << (index * 8U);
					bitsConsumed_ = 8U - HighBit32(lastByte);
					bitsConsumed_ += static_cast<std::uint32_t>((8U - size) * 8U);
				}
				return true;
			}

			// Reads the next `count` bits without consuming them.
			std::uint64_t LookBits(std::uint32_t count) const
			{
				if (count == 0)
					return 0;
				const std::uint32_t start = 64U - bitsConsumed_ - count;
				return (container_ >> start) & ((1ULL << count) - 1ULL);
			}

			// Reads the next `count` bits without consuming them. The caller
			// must guarantee that the bits are present in the container.
			std::uint64_t LookBitsFast(std::uint32_t count) const
			{
				if (count == 0)
					return 0;
				return (container_ << bitsConsumed_) >> (64U - count);
			}

			void SkipBits(std::uint32_t count) { bitsConsumed_ += count; }

			std::uint64_t ReadBits(std::uint32_t count)
			{
				if (count == 0)
					return 0;
				const std::uint64_t value = LookBits(count);
				SkipBits(count);
				return value;
			}

			std::uint64_t ReadBitsFast(std::uint32_t count)
			{
				if (count == 0)
					return 0;
				const std::uint64_t value = LookBitsFast(count);
				SkipBits(count);
				return value;
			}

			// Refills the bit container. This is a port of
			// `BIT_reloadDStream` and never reads outside the buffer.
			Status Reload()
			{
				if (bitsConsumed_ > 64)
				{
					overflow_ = true;
					return Status::Overflow;
				}

				if (ptr_ >= data_ + 8)
					return ReloadInternal();

				if (ptr_ == data_)
				{
					// The end of the stream was reached; no update is needed.
					if (bitsConsumed_ < 64)
						return Status::EndOfBuffer;
					completed_ = true;
					return Status::Completed;
				}

				// A cautious update: the container would read past the start of
				// the buffer, so only the available bytes are consumed.
				std::size_t byteCount = bitsConsumed_ >> 3U;
				Status result = Status::Unfinished;
				if (ptr_ - byteCount < data_)
				{
					byteCount = static_cast<std::size_t>(ptr_ - data_);
					result = Status::EndOfBuffer;
				}
				ptr_ -= byteCount;
				bitsConsumed_ -= static_cast<std::uint32_t>(byteCount) * 8U;
				container_ = ReadUint64(ptr_);
				return result;
			}

			// Refills only when at least 8 bytes remain, mirroring
			// `BIT_reloadDStreamFast`.
			Status ReloadFast()
			{
				if (ptr_ < data_ + 8)
					return Status::Overflow;
				return ReloadInternal();
			}

			bool Overflowed() const { return overflow_; }
			bool EndOfStream() const { return ptr_ == data_ && bitsConsumed_ == 64; }

		private:
			Status ReloadInternal()
			{
				ptr_ -= bitsConsumed_ >> 3U;
				bitsConsumed_ &= 7U;
				container_ = ReadUint64(ptr_);
				return Status::Unfinished;
			}

			static std::uint64_t ReadUint64(const std::uint8_t* data)
			{
				return static_cast<std::uint64_t>(ReadUint32(data)) | (static_cast<std::uint64_t>(ReadUint32(data + 4)) << 32U);
			}

			const std::uint8_t* data_ = nullptr;
			const std::uint8_t* ptr_ = nullptr;
			std::size_t size_ = 0;
			std::uint64_t container_ = 0;
			std::uint32_t bitsConsumed_ = 0;
			bool overflow_ = false;
			bool completed_ = false;
		};

		// ------------------------------------------------------------------
		// FSE decoding tables.
		// ------------------------------------------------------------------
		struct FseEntry
		{
			std::uint8_t symbol = 0;
			std::uint8_t nbBits = 0;
			std::uint16_t newState = 0;
		};

		// The generic FSE table used by the Huffman weight decoder.
		struct FseDTable
		{
			std::uint8_t tableLog = 0;
			std::vector<FseEntry> entries;
		};

		// The sequence tables additionally carry the base value and the number
		// of additional bits.
		struct SeqSymbol
		{
			std::uint16_t nextState = 0;
			std::uint8_t nbAdditionalBits = 0;
			std::uint8_t nbBits = 0;
			std::uint32_t baseValue = 0;
		};

		struct SeqDTable
		{
			std::uint8_t tableLog = 0;
			std::vector<SeqSymbol> entries;
		};

		inline std::size_t FseTableStep(std::size_t tableSize)
		{
			return (tableSize >> 1U) + (tableSize >> 3U) + 3U;
		}

		// Reads a normalized counter (the FSE table description) from the
		// stream. This is a direct port of zstd's `FSE_readNCount_body`.
		bool ReadNormalizedCounter(
			std::int16_t* normalizedCounter,
			std::size_t maxSymbolValue,
			std::size_t& maxSymbolOut,
			std::size_t& tableLogOut,
			const std::uint8_t* data,
			std::size_t size,
			std::size_t& bytesRead,
			std::string* error)
		{
			bytesRead = 0;
			maxSymbolOut = 0;
			tableLogOut = 0;
			if (!data || size == 0)
			{
				if (error)
					*error = "Empty FSE table description";
				return false;
			}

			const std::size_t maxSv1 = maxSymbolValue + 1;
			for (std::size_t index = 0; index < maxSv1; ++index)
				normalizedCounter[index] = 0;

			if (size < 8)
			{
				// The reference implementation needs at least eight bytes to
				// read ahead; it copies the header into a zero padded buffer.
				std::uint8_t buffer[8] = {};
				std::memcpy(buffer, data, size);
				return ReadNormalizedCounter(
						   normalizedCounter, maxSymbolValue, maxSymbolOut, tableLogOut, buffer, sizeof(buffer), bytesRead, error) &&
					   (bytesRead <= size);
			}

			const std::uint8_t* ip = data;
			const std::uint8_t* const iend = data + size;

			std::uint32_t bitStream = ReadUint32(ip);
			int nbBits = static_cast<int>(bitStream & 0xFU) + static_cast<int>(kFseMinTableLog);
			if (nbBits > 15)
			{
				if (error)
					*error = "FSE table log is too large";
				return false;
			}
			bitStream >>= 4U;
			int bitCount = 4;
			tableLogOut = static_cast<std::size_t>(nbBits);

			int remaining = (1 << nbBits) + 1;
			int threshold = 1 << nbBits;
			++nbBits;

			std::size_t charnum = 0;
			bool previous0 = false;

			for (;;)
			{
				if (previous0)
				{
					// Count the number of repeats: each 0b11 code means one more
					// repeat.
					int repeats = static_cast<int>(CountTrailingZeros32(~bitStream | 0x80000000U)) >> 1;
					while (repeats >= 12)
					{
						charnum += 3U * 12U;
						if (ip <= iend - 7)
							ip += 3;
						else
						{
							bitCount -= static_cast<int>(8U * static_cast<std::size_t>(iend - 7 - ip));
							bitCount &= 31;
							ip = iend - 4;
						}
						bitStream = ReadUint32(ip) >> static_cast<unsigned>(bitCount);
						repeats = static_cast<int>(CountTrailingZeros32(~bitStream | 0x80000000U)) >> 1;
					}
					charnum += static_cast<std::size_t>(3 * repeats);
					bitStream >>= static_cast<unsigned>(2 * repeats);
					bitCount += 2 * repeats;

					charnum += static_cast<std::size_t>(bitStream & 3U);
					bitCount += 2;

					if (charnum >= maxSv1)
						break;

					if (ip <= iend - 7 || (ip + (bitCount >> 3) <= iend - 4))
					{
						ip += bitCount >> 3;
						bitCount &= 7;
					}
					else
					{
						bitCount -= static_cast<int>(8U * static_cast<std::size_t>(iend - 4 - ip));
						bitCount &= 31;
						ip = iend - 4;
					}
					bitStream = ReadUint32(ip) >> static_cast<unsigned>(bitCount);
				}

				{
					const int max = (2 * threshold - 1) - remaining;
					int count;

					if ((bitStream & static_cast<std::uint32_t>(threshold - 1)) < static_cast<std::uint32_t>(max))
					{
						count = static_cast<int>(bitStream & static_cast<std::uint32_t>(threshold - 1));
						bitCount += nbBits - 1;
					}
					else
					{
						count = static_cast<int>(bitStream & static_cast<std::uint32_t>(2 * threshold - 1));
						if (count >= threshold)
							count -= max;
						bitCount += nbBits;
					}

					--count;
					if (count >= 0)
						remaining -= count;
					else
						remaining += count;

					if (charnum >= maxSv1)
					{
						if (error)
							*error = "FSE table description has too many symbols";
						return false;
					}

					normalizedCounter[charnum++] = static_cast<std::int16_t>(count);
					previous0 = (count == 0);

					if (remaining < threshold)
					{
						if (remaining <= 1)
							break;
						nbBits = static_cast<int>(HighBit32(static_cast<std::uint32_t>(remaining))) + 1;
						threshold = 1 << (nbBits - 1);
					}
					if (charnum >= maxSv1)
						break;

					if (ip <= iend - 7 || (ip + (bitCount >> 3) <= iend - 4))
					{
						ip += bitCount >> 3;
						bitCount &= 7;
					}
					else
					{
						bitCount -= static_cast<int>(8U * static_cast<std::size_t>(iend - 4 - ip));
						bitCount &= 31;
						ip = iend - 4;
					}
					bitStream = ReadUint32(ip) >> static_cast<unsigned>(bitCount);
				}
			}

			if (remaining != 1)
			{
				if (error)
					*error = "Corrupt FSE table description";
				return false;
			}
			if (charnum > maxSv1)
			{
				if (error)
					*error = "FSE table description has too many symbols";
				return false;
			}
			if (bitCount > 32)
			{
				if (error)
					*error = "Corrupt FSE table description";
				return false;
			}

			maxSymbolOut = charnum - 1;
			ip += static_cast<std::size_t>((bitCount + 7) >> 3);
			bytesRead = static_cast<std::size_t>(ip - data);
			return true;
		}

		// Builds the generic FSE decoding table (used by the Huffman weight
		// decoder).
		bool BuildFseDTable(
			FseDTable& table, const std::int16_t* normalizedCounter, std::size_t maxSymbolValue, std::size_t tableLog, std::string* error)
		{
			table.tableLog = static_cast<std::uint8_t>(tableLog);
			const std::size_t tableSize = static_cast<std::size_t>(1) << tableLog;
			table.entries.assign(tableSize, FseEntry {});

			std::vector<std::uint16_t> symbolNext(maxSymbolValue + 1, 0);
			std::size_t highThreshold = tableSize - 1;

			for (std::size_t symbol = 0; symbol <= maxSymbolValue; ++symbol)
			{
				if (normalizedCounter[symbol] == -1)
				{
					table.entries[highThreshold--].symbol = static_cast<std::uint8_t>(symbol);
					symbolNext[symbol] = 1;
				}
				else
				{
					symbolNext[symbol] = static_cast<std::uint16_t>(normalizedCounter[symbol]);
				}
			}

			// Spread the symbols.
			const std::size_t tableMask = tableSize - 1;
			const std::size_t step = FseTableStep(tableSize);
			std::size_t position = 0;
			for (std::size_t symbol = 0; symbol <= maxSymbolValue; ++symbol)
			{
				const int count = normalizedCounter[symbol];
				for (int index = 0; index < count; ++index)
				{
					table.entries[position].symbol = static_cast<std::uint8_t>(symbol);
					position = (position + step) & tableMask;
					while (position > highThreshold)
						position = (position + step) & tableMask;
				}
			}
			if (position != 0)
			{
				if (error)
					*error = "Corrupt FSE table";
				return false;
			}

			// Compute the state transitions.
			for (std::size_t index = 0; index < tableSize; ++index)
			{
				const std::size_t symbol = table.entries[index].symbol;
				const std::uint32_t nextState = symbolNext[symbol]++;
				table.entries[index].nbBits = static_cast<std::uint8_t>(tableLog - HighBit32(nextState));
				table.entries[index].newState = static_cast<std::uint16_t>((nextState << table.entries[index].nbBits) - tableSize);
			}
			return true;
		}

		// ------------------------------------------------------------------
		// Huffman decoding.
		// ------------------------------------------------------------------
		struct HufEntry
		{
			std::uint8_t symbol = 0;
			std::uint8_t nbBits = 0;
		};

		struct HufDTable
		{
			std::uint8_t tableLog = 0;
			std::vector<HufEntry> entries;
		};

		// Reads the Huffman table description and builds the decoding table.
		// This is a port of zstd's `HUF_readStats_body` and
		// `HUF_readDTableX1_wksp`.
		bool ReadHufDTable(HufDTable& table, const std::uint8_t* data, std::size_t size, std::size_t& bytesRead, std::string* error)
		{
			bytesRead = 0;
			if (!data || size == 0)
			{
				if (error)
					*error = "Empty Huffman table description";
				return false;
			}

			std::vector<std::uint8_t> huffWeight(kHufSymbolValueMax + 1, 0);
			std::uint32_t rankStats[kHufTableLogMax + 2] = {};

			std::size_t headerSize = data[0];
			std::size_t weightCount = 0;

			if (headerSize >= 128)
			{
				// Direct representation: 4 bits per weight.
				weightCount = headerSize - 127;
				headerSize = (weightCount + 1) / 2;
				if (headerSize + 1 > size)
				{
					if (error)
						*error = "Truncated Huffman table description";
					return false;
				}
				if (weightCount > kHufSymbolValueMax)
				{
					if (error)
						*error = "Huffman table has too many symbols";
					return false;
				}
				const std::uint8_t* ip = data + 1;
				for (std::size_t index = 0; index < weightCount; index += 2)
				{
					huffWeight[index] = static_cast<std::uint8_t>(ip[index / 2] >> 4U);
					if (index + 1 < weightCount)
						huffWeight[index + 1] = static_cast<std::uint8_t>(ip[index / 2] & 0x0FU);
				}
			}
			else
			{
				// FSE compressed weights.
				if (headerSize + 1 > size)
				{
					if (error)
						*error = "Truncated Huffman table description";
					return false;
				}

				std::int16_t normalizedCounter[256] = {};
				std::size_t maxSymbol = 255;
				std::size_t tableLog = 0;
				std::size_t counterBytes = 0;
				if (!ReadNormalizedCounter(normalizedCounter, 255, maxSymbol, tableLog, data + 1, headerSize, counterBytes, error))
				{
					return false;
				}
				if (counterBytes > headerSize)
				{
					if (error)
						*error = "Truncated Huffman table description";
					return false;
				}

				FseDTable fseTable;
				if (!BuildFseDTable(fseTable, normalizedCounter, maxSymbol, tableLog, error))
					return false;

				// The weights are a single FSE stream with two interleaved
				// states. The number of decoded weights is determined by the
				// bit stream itself, not by a fixed count.
				BitStream stream;
				if (!stream.Init(data + 1 + counterBytes, headerSize - counterBytes))
				{
					if (error)
						*error = "Corrupt Huffman weight stream";
					return false;
				}

				if (fseTable.tableLog == 0 || fseTable.entries.empty())
				{
					if (error)
						*error = "Corrupt Huffman weight stream";
					return false;
				}

				const std::uint32_t fseTableLog = fseTable.tableLog;
				std::uint32_t state1 = static_cast<std::uint32_t>(stream.ReadBits(fseTableLog));
				std::uint32_t state2 = static_cast<std::uint32_t>(stream.ReadBits(fseTableLog));
				if (state1 >= fseTable.entries.size() || state2 >= fseTable.entries.size())
				{
					if (error)
						*error = "Corrupt Huffman weight stream";
					return false;
				}

				// At most `hwSize - 1` weights are decoded; the last one is
				// implied by the table description.
				const std::size_t maxWeights = kHufSymbolValueMax;
				std::size_t decoded = 0;
				bool overflow = false;

				// The reference implementation alternates between the two
				// states and stops when the bit stream is exhausted.
				for (;;)
				{
					if (decoded + 1 >= maxWeights)
						break;

					const FseEntry& entry = fseTable.entries[state1];
					if (decoded < maxWeights)
						huffWeight[decoded++] = entry.symbol;

					const std::uint32_t lowBits = static_cast<std::uint32_t>(stream.ReadBits(entry.nbBits));
					state1 = static_cast<std::uint32_t>(entry.newState) + lowBits;
					if (state1 >= fseTable.entries.size())
					{
						overflow = true;
						break;
					}

					if (stream.Reload() == BitStream::Status::Overflow)
					{
						// The stream is exhausted: the remaining symbol of
						// the second state is still valid.
						const FseEntry& tailEntry = fseTable.entries[state2];
						if (decoded < maxWeights)
							huffWeight[decoded++] = tailEntry.symbol;
						break;
					}

					if (decoded + 1 >= maxWeights)
						break;

					const FseEntry& entry2 = fseTable.entries[state2];
					huffWeight[decoded++] = entry2.symbol;

					const std::uint32_t lowBits2 = static_cast<std::uint32_t>(stream.ReadBits(entry2.nbBits));
					state2 = static_cast<std::uint32_t>(entry2.newState) + lowBits2;
					if (state2 >= fseTable.entries.size())
					{
						overflow = true;
						break;
					}

					if (stream.Reload() == BitStream::Status::Overflow)
					{
						const FseEntry& tailEntry = fseTable.entries[state1];
						if (decoded < maxWeights)
							huffWeight[decoded++] = tailEntry.symbol;
						break;
					}
				}

				if (overflow)
				{
					if (error)
						*error = "Corrupt Huffman weight stream";
					return false;
				}
				if (decoded == 0)
				{
					if (error)
						*error = "Corrupt Huffman weight stream";
					return false;
				}
				weightCount = decoded;
			}

			// Collect the weight statistics.
			std::uint32_t weightTotal = 0;
			for (std::size_t index = 0; index < weightCount; ++index)
			{
				if (huffWeight[index] > kHufTableLogMax)
				{
					if (error)
						*error = "Corrupt Huffman table";
					return false;
				}
				rankStats[huffWeight[index]]++;
				weightTotal += (1U << huffWeight[index]) >> 1U;
			}
			if (weightTotal == 0)
			{
				if (error)
					*error = "Corrupt Huffman table";
				return false;
			}

			// The last symbol's weight is implied.
			const std::size_t tableLog = static_cast<std::size_t>(HighBit32(weightTotal)) + 1;
			if (tableLog > kHufTableLogMax)
			{
				if (error)
					*error = "Huffman table log is too large";
				return false;
			}
			{
				const std::uint32_t total = 1U << tableLog;
				const std::uint32_t rest = total - weightTotal;
				const std::uint32_t verify = 1U << HighBit32(rest);
				const std::uint32_t lastWeight = HighBit32(rest) + 1;
				if (verify != rest)
				{
					if (error)
						*error = "Corrupt Huffman table";
					return false;
				}
				if (weightCount > kHufSymbolValueMax)
				{
					if (error)
						*error = "Huffman table has too many symbols";
					return false;
				}
				huffWeight[weightCount] = static_cast<std::uint8_t>(lastWeight);
				rankStats[lastWeight]++;
			}

			if (rankStats[1] < 2 || (rankStats[1] & 1U) != 0)
			{
				if (error)
					*error = "Corrupt Huffman table";
				return false;
			}

			const std::size_t symbolCount = weightCount + 1;

			// Order the symbols by weight.
			std::uint32_t rankStart[kHufTableLogMax + 2] = {};
			std::uint32_t nextRankStart = 0;
			for (std::size_t rank = 0; rank <= tableLog; ++rank)
			{
				rankStart[rank] = nextRankStart;
				nextRankStart += rankStats[rank];
			}

			std::vector<std::uint8_t> symbols(symbolCount, 0);
			std::vector<std::uint32_t> rankCursor(rankStart, rankStart + tableLog + 1);
			for (std::size_t symbol = 0; symbol < symbolCount; ++symbol)
			{
				const std::size_t weight = huffWeight[symbol];
				if (weight > tableLog)
				{
					if (error)
						*error = "Corrupt Huffman table";
					return false;
				}
				symbols[rankCursor[weight]++] = static_cast<std::uint8_t>(symbol);
			}

			// Fill the decoding table.
			table.tableLog = static_cast<std::uint8_t>(tableLog);
			const std::size_t tableSize = static_cast<std::size_t>(1) << tableLog;
			table.entries.assign(tableSize, HufEntry {});

			std::size_t symbolIndex = rankStats[0];
			std::size_t tableIndex = 0;
			for (std::size_t weight = 1; weight <= tableLog; ++weight)
			{
				const std::size_t symbolCountForWeight = rankStats[weight];
				const std::size_t length = (static_cast<std::size_t>(1) << weight) >> 1U;
				const std::uint8_t nbBits = static_cast<std::uint8_t>(tableLog + 1 - weight);
				for (std::size_t index = 0; index < symbolCountForWeight; ++index)
				{
					HufEntry entry;
					entry.symbol = symbols[symbolIndex + index];
					entry.nbBits = nbBits;
					for (std::size_t copy = 0; copy < length; ++copy)
					{
						if (tableIndex >= tableSize)
						{
							if (error)
								*error = "Corrupt Huffman table";
							return false;
						}
						table.entries[tableIndex++] = entry;
					}
				}
			}
			if (tableIndex != tableSize)
			{
				if (error)
					*error = "Corrupt Huffman table";
				return false;
			}

			bytesRead = headerSize + 1;
			return true;
		}

		// Decodes a single Huffman coded stream.
		bool HufDecodeStream(
			const HufDTable& table,
			const std::uint8_t* data,
			std::size_t size,
			std::uint8_t* output,
			std::size_t outputSize,
			std::string* error)
		{
			BitStream stream;
			if (!stream.Init(data, size))
			{
				if (error)
					*error = "Corrupt Huffman stream";
				return false;
			}

			const std::uint32_t tableLog = table.tableLog;
			for (std::size_t index = 0; index < outputSize; ++index)
			{
				// The reference implementation reloads the bit container before
				// every symbol; the reload only fails when the stream is
				// exhausted, in which case the remaining bits are still in the
				// container.
				const BitStream::Status status = stream.Reload();
				if (status == BitStream::Status::Overflow)
				{
					if (error)
						*error = "Corrupt Huffman stream";
					return false;
				}
				if (tableLog > 32 || stream.LookBits(tableLog) >= table.entries.size())
				{
					if (error)
						*error = "Corrupt Huffman stream";
					return false;
				}
				const HufEntry& entry = table.entries[static_cast<std::size_t>(stream.LookBits(tableLog))];
				output[index] = entry.symbol;
				stream.SkipBits(entry.nbBits);
			}
			return true;
		}

		// Decodes the four stream Huffman literal block.
		bool HufDecode4Streams(
			const HufDTable& table,
			const std::uint8_t* data,
			std::size_t size,
			std::uint8_t* output,
			std::size_t outputSize,
			std::string* error)
		{
			if (size < 10)
			{
				if (error)
					*error = "Truncated Huffman literal block";
				return false;
			}
			if (outputSize < 6)
			{
				if (error)
					*error = "Huffman literal block is too small";
				return false;
			}

			const std::size_t length1 = ReadUint16(data);
			const std::size_t length2 = ReadUint16(data + 2);
			const std::size_t length3 = ReadUint16(data + 4);
			if (length1 + length2 + length3 + 6 > size)
			{
				if (error)
					*error = "Truncated Huffman literal block";
				return false;
			}
			const std::size_t length4 = size - (length1 + length2 + length3 + 6);

			const std::uint8_t* const stream1 = data + 6;
			const std::uint8_t* const stream2 = stream1 + length1;
			const std::uint8_t* const stream3 = stream2 + length2;
			const std::uint8_t* const stream4 = stream3 + length3;

			const std::size_t segmentSize = (outputSize + 3) / 4;
			std::uint8_t* const output2 = output + segmentSize;
			std::uint8_t* const output3 = output2 + segmentSize;
			std::uint8_t* const output4 = output3 + segmentSize;

			const std::size_t size1 = std::min(segmentSize, outputSize);
			const std::size_t size2 = std::min(segmentSize, outputSize > segmentSize ? outputSize - segmentSize : 0);
			const std::size_t size3 = std::min(segmentSize, outputSize > segmentSize * 2 ? outputSize - segmentSize * 2 : 0);
			const std::size_t size4 = outputSize > segmentSize * 3 ? outputSize - segmentSize * 3 : 0;

			if (!HufDecodeStream(table, stream1, length1, output, size1, error))
				return false;
			if (!HufDecodeStream(table, stream2, length2, output2, size2, error))
				return false;
			if (!HufDecodeStream(table, stream3, length3, output3, size3, error))
				return false;
			if (!HufDecodeStream(table, stream4, length4, output4, size4, error))
				return false;
			return true;
		}

		// ------------------------------------------------------------------
		// Sequence decoding.
		// ------------------------------------------------------------------
		// zstd's `SymbolEncodingType_e`. The literal section and the sequence
		// section use the same numbering but interpret it differently: the
		// literal section calls 0 "raw" and the sequence section calls it
		// "predefined".
		enum class SymbolEncodingType : std::uint8_t
		{
			Predefined = 0,
			Rle = 1,
			FseCompressed = 2,
			Repeat = 3,
			Raw = 0,
		};

		// Builds an FSE sequence table. This is a port of zstd's
		// `ZSTD_buildFSETable_body`.
		bool BuildSeqDTable(
			SeqDTable& table,
			const std::int16_t* normalizedCounter,
			std::size_t maxSymbolValue,
			const std::uint32_t* baseValue,
			const std::uint8_t* nbAdditionalBits,
			std::size_t tableLog,
			std::string* error)
		{
			table.tableLog = static_cast<std::uint8_t>(tableLog);
			const std::size_t tableSize = static_cast<std::size_t>(1) << tableLog;
			table.entries.assign(tableSize, SeqSymbol {});

			std::vector<std::uint16_t> symbolNext(maxSymbolValue + 1, 0);
			std::size_t highThreshold = tableSize - 1;

			for (std::size_t symbol = 0; symbol <= maxSymbolValue; ++symbol)
			{
				if (normalizedCounter[symbol] == -1)
				{
					table.entries[highThreshold--].baseValue = static_cast<std::uint32_t>(symbol);
					symbolNext[symbol] = 1;
				}
				else
				{
					symbolNext[symbol] = static_cast<std::uint16_t>(normalizedCounter[symbol]);
				}
			}

			const std::size_t tableMask = tableSize - 1;
			const std::size_t step = FseTableStep(tableSize);
			std::size_t position = 0;
			for (std::size_t symbol = 0; symbol <= maxSymbolValue; ++symbol)
			{
				const int count = normalizedCounter[symbol];
				for (int index = 0; index < count; ++index)
				{
					table.entries[position].baseValue = static_cast<std::uint32_t>(symbol);
					position = (position + step) & tableMask;
					while (position > highThreshold)
						position = (position + step) & tableMask;
				}
			}
			if (position != 0)
			{
				if (error)
					*error = "Corrupt FSE sequence table";
				return false;
			}

			for (std::size_t index = 0; index < tableSize; ++index)
			{
				const std::size_t symbol = table.entries[index].baseValue;
				const std::uint32_t nextState = symbolNext[symbol]++;
				table.entries[index].nbBits = static_cast<std::uint8_t>(tableLog - HighBit32(nextState));
				table.entries[index].nextState = static_cast<std::uint16_t>((nextState << table.entries[index].nbBits) - tableSize);
				table.entries[index].nbAdditionalBits = nbAdditionalBits[symbol];
				table.entries[index].baseValue = baseValue[symbol];
			}
			return true;
		}

		// Builds the default (predefined) sequence tables from the default
		// normalized counters.
		bool BuildDefaultSeqDTable(
			SeqDTable& table,
			const std::int16_t* defaultNorm,
			std::size_t maxSymbolValue,
			const std::uint32_t* baseValue,
			const std::uint8_t* nbAdditionalBits,
			std::size_t tableLog,
			std::string* error)
		{
			return BuildSeqDTable(table, defaultNorm, maxSymbolValue, baseValue, nbAdditionalBits, tableLog, error);
		}

		struct Sequence
		{
			std::size_t literalLength = 0;
			std::size_t matchLength = 0;
			std::size_t offset = 0;
		};

		struct SeqState
		{
			std::uint32_t state = 0;
			const SeqDTable* table = nullptr;
		};

		// The decoder state that persists between blocks.
		struct DecodeContext
		{
			SeqDTable llTable;
			SeqDTable ofTable;
			SeqDTable mlTable;
			bool hasPredefined = false;
			bool hasHufTable = false;
			HufDTable hufTable;

			// The repeat offsets carry over between the blocks of a frame.
			std::size_t prevOffset[3] = {1, 4, 8};
		};

		void InitSeqState(SeqState& state, BitStream& stream, const SeqDTable& table)
		{
			state.table = &table;
			state.state = static_cast<std::uint32_t>(stream.ReadBits(table.tableLog));
			stream.Reload();
		}

		// Reads the sequence section header and builds the sequence tables.
		bool DecodeSeqHeaders(
			DecodeContext& context,
			std::size_t& nbSequences,
			const std::uint8_t* data,
			std::size_t size,
			std::size_t& bytesRead,
			std::string* error)
		{
			bytesRead = 0;
			if (!data || size == 0)
			{
				if (error)
					*error = "Empty sequence section";
				return false;
			}

			const std::uint8_t* ip = data;
			const std::uint8_t* const iend = data + size;

			std::size_t count = *ip++;
			if (count > 0x7F)
			{
				if (count == 0xFF)
				{
					if (ip + 2 > iend)
					{
						if (error)
							*error = "Truncated sequence section";
						return false;
					}
					count = static_cast<std::size_t>(ReadUint16(ip)) + 0x7F00U;
					ip += 2;
				}
				else
				{
					if (ip >= iend)
					{
						if (error)
							*error = "Truncated sequence section";
						return false;
					}
					count = static_cast<std::size_t>((count - 0x80U) << 8U) + *ip++;
				}
			}
			nbSequences = count;

			if (count == 0)
			{
				if (ip != iend)
				{
					if (error)
						*error = "Trailing data in the sequence section";
					return false;
				}
				bytesRead = static_cast<std::size_t>(ip - data);
				return true;
			}

			if (ip >= iend)
			{
				if (error)
					*error = "Truncated sequence section";
				return false;
			}
			if ((*ip & 3U) != 0)
			{
				if (error)
					*error = "Corrupt sequence section header";
				return false;
			}

			const SymbolEncodingType llType = static_cast<SymbolEncodingType>(*ip >> 6U);
			const SymbolEncodingType ofType = static_cast<SymbolEncodingType>((*ip >> 4U) & 3U);
			const SymbolEncodingType mlType = static_cast<SymbolEncodingType>((*ip >> 2U) & 3U);
			++ip;

			struct TableSpec
			{
				SymbolEncodingType type;
				SeqDTable* table;
				const std::int16_t* defaultNorm;
				std::size_t defaultNormLog;
				std::size_t maxSymbol;
				const std::uint32_t* baseValue;
				const std::uint8_t* nbAdditionalBits;
				std::size_t maxLog;
			};

			const TableSpec specs[3] = {
				{llType, &context.llTable, kLLDefaultNorm, 6, kMaxLL, kLLBase, kLLBits, kLLFseLog},
				{ofType, &context.ofTable, kOffDefaultNorm, 5, kDefaultMaxOff, kOffBase, kOffBits, kOffFseLog},
				{mlType, &context.mlTable, kMLDefaultNorm, 6, kMaxML, kMLBase, kMLBits, kMLFseLog},
			};

			for (const TableSpec& spec : specs)
			{
				switch (spec.type)
				{
				case SymbolEncodingType::Predefined:
					if (!BuildDefaultSeqDTable(
							*spec.table,
							spec.defaultNorm,
							spec.maxSymbol,
							spec.baseValue,
							spec.nbAdditionalBits,
							spec.defaultNormLog,
							error))
						return false;
					context.hasPredefined = true;
					break;

				case SymbolEncodingType::Rle:
				{
					if (ip >= iend)
					{
						if (error)
							*error = "Truncated sequence section";
						return false;
					}
					const std::uint8_t symbol = *ip++;
					if (symbol > spec.maxSymbol)
					{
						if (error)
							*error = "Corrupt RLE sequence table";
						return false;
					}
					spec.table->tableLog = 0;
					spec.table->entries.assign(1, SeqSymbol {});
					spec.table->entries[0].baseValue = spec.baseValue[symbol];
					spec.table->entries[0].nbAdditionalBits = spec.nbAdditionalBits[symbol];
					spec.table->entries[0].nbBits = 0;
					spec.table->entries[0].nextState = 0;
					break;
				}

				case SymbolEncodingType::FseCompressed:
				{
					std::int16_t normalizedCounter[64] = {};
					std::size_t maxSymbol = spec.maxSymbol;
					std::size_t tableLog = 0;
					std::size_t headerBytes = 0;
					if (!ReadNormalizedCounter(
							normalizedCounter,
							spec.maxSymbol,
							maxSymbol,
							tableLog,
							ip,
							static_cast<std::size_t>(iend - ip),
							headerBytes,
							error))
						return false;
					if (tableLog > spec.maxLog)
					{
						if (error)
							*error = "FSE sequence table log is too large";
						return false;
					}
					if (!BuildSeqDTable(*spec.table, normalizedCounter, maxSymbol, spec.baseValue, spec.nbAdditionalBits, tableLog, error))
						return false;
					ip += headerBytes;
					break;
				}

				case SymbolEncodingType::Repeat:
				default:
					// The previous table is reused; the table must exist.
					if (spec.table->entries.empty())
					{
						if (error)
							*error = "No previous sequence table to repeat";
						return false;
					}
					break;
				}
			}

			bytesRead = static_cast<std::size_t>(ip - data);
			return true;
		}

		// Decodes one sequence from the bit stream.
		bool DecodeSequence(
			SeqState& llState,
			SeqState& mlState,
			SeqState& ofState,
			BitStream& stream,
			std::size_t& prevOffset0,
			std::size_t& prevOffset1,
			std::size_t& prevOffset2,
			Sequence& sequence,
			bool isLastSequence,
			std::string* error)
		{
			if (llState.state >= llState.table->entries.size() || mlState.state >= mlState.table->entries.size() ||
				ofState.state >= ofState.table->entries.size())
			{
				if (error)
					*error = "Corrupt sequence state";
				return false;
			}

			const SeqSymbol& llInfo = llState.table->entries[llState.state];
			const SeqSymbol& mlInfo = mlState.table->entries[mlState.state];
			const SeqSymbol& ofInfo = ofState.table->entries[ofState.state];

			sequence.matchLength = mlInfo.baseValue;
			sequence.literalLength = llInfo.baseValue;

			const std::uint32_t ofBase = ofInfo.baseValue;
			const std::uint32_t llBits = llInfo.nbAdditionalBits;
			const std::uint32_t mlBits = mlInfo.nbAdditionalBits;
			const std::uint32_t ofBits = ofInfo.nbAdditionalBits;

			const std::uint16_t llNext = llInfo.nextState;
			const std::uint16_t mlNext = mlInfo.nextState;
			const std::uint16_t ofNext = ofInfo.nextState;
			const std::uint32_t llNbBits = llInfo.nbBits;
			const std::uint32_t mlNbBits = mlInfo.nbBits;
			const std::uint32_t ofNbBits = ofInfo.nbBits;

			{
				std::size_t offset = 0;
				if (ofBits > 1)
				{
					offset = ofBase + static_cast<std::size_t>(stream.ReadBits(ofBits));
					prevOffset2 = prevOffset1;
					prevOffset1 = prevOffset0;
					prevOffset0 = offset;
				}
				else
				{
					const bool ll0 = (llInfo.baseValue == 0);
					if (ofBits == 0)
					{
						if (ll0)
						{
							offset = prevOffset1;
							prevOffset1 = prevOffset0;
							prevOffset0 = offset;
						}
						else
						{
							offset = prevOffset0;
						}
					}
					else
					{
						offset = ofBase + (ll0 ? 1U : 0U) + static_cast<std::size_t>(stream.ReadBits(1));
						std::size_t temp = 0;
						if (offset == 1)
							temp = prevOffset1;
						else if (offset == 3)
							temp = prevOffset0 - 1;
						else if (offset >= 2)
							temp = prevOffset2;
						else
							temp = prevOffset0;
						// 0 is not valid: the input is corrupted, so the offset
						// is forced to -1 and the error is caught when the
						// sequence is executed.
						temp -= (temp == 0) ? 1 : 0;
						prevOffset2 = (offset == 1) ? prevOffset2 : prevOffset1;
						prevOffset1 = prevOffset0;
						prevOffset0 = offset = temp;
					}
				}
				sequence.offset = offset;
			}

			if (mlBits > 0)
				sequence.matchLength += static_cast<std::size_t>(stream.ReadBits(mlBits));

			if (llBits > 0)
				sequence.literalLength += static_cast<std::size_t>(stream.ReadBits(llBits));

			if (!isLastSequence)
			{
				llState.state = static_cast<std::uint32_t>(llNext) + static_cast<std::uint32_t>(stream.ReadBits(llNbBits));
				mlState.state = static_cast<std::uint32_t>(mlNext) + static_cast<std::uint32_t>(stream.ReadBits(mlNbBits));
				ofState.state = static_cast<std::uint32_t>(ofNext) + static_cast<std::uint32_t>(stream.ReadBits(ofNbBits));
				// The reference implementation reloads the bit container after
				// the state updates so that the next sequence has a full
				// container available.
				stream.Reload();
			}

			if (stream.Overflowed())
			{
				if (error)
					*error = "Corrupt sequence bit stream";
				return false;
			}
			return true;
		}

		// ------------------------------------------------------------------
		// Block decoding.
		// ------------------------------------------------------------------
		enum class BlockType : std::uint8_t
		{
			Raw = 0,
			Rle = 1,
			Compressed = 2,
			Reserved = 3,
		};

		// Decodes the literals section of a compressed block.
		bool DecodeLiterals(
			DecodeContext& context,
			const std::uint8_t* data,
			std::size_t size,
			std::vector<std::uint8_t>& literals,
			std::size_t& bytesRead,
			std::string* error)
		{
			bytesRead = 0;
			literals.clear();
			if (size < 2)
			{
				if (error)
					*error = "Truncated literals section";
				return false;
			}

			const SymbolEncodingType litType = static_cast<SymbolEncodingType>(data[0] & 3U);
			const std::uint32_t literalSizeCode = (data[0] >> 2U) & 3U;

			// The raw literals section stores the literals verbatim.
			if (litType == SymbolEncodingType::Raw)
			{
				std::size_t headerSize = 0;
				std::size_t litSize = 0;
				switch (literalSizeCode)
				{
				case 0:
				case 2:
				default:
					headerSize = 1;
					litSize = data[0] >> 3U;
					break;
				case 1:
					headerSize = 2;
					if (size < 2)
					{
						if (error)
							*error = "Truncated literals section";
						return false;
					}
					litSize = ReadUint16(data) >> 4U;
					break;
				case 3:
					headerSize = 3;
					if (size < 3)
					{
						if (error)
							*error = "Truncated literals section";
						return false;
					}
					litSize = ReadUint24(data) >> 4U;
					break;
				}

				if (litSize > kBlockSizeMax)
				{
					if (error)
						*error = "Literals section is too large";
					return false;
				}
				if (headerSize + litSize > size)
				{
					if (error)
						*error = "Truncated literals section";
					return false;
				}
				literals.assign(data + headerSize, data + headerSize + litSize);
				bytesRead = headerSize + litSize;
				return true;
			}

			// The RLE literals section stores a single repeated byte.
			if (litType == SymbolEncodingType::Rle)
			{
				std::size_t headerSize = 0;
				std::size_t litSize = 0;
				switch (literalSizeCode)
				{
				case 0:
				case 2:
				default:
					headerSize = 1;
					litSize = data[0] >> 3U;
					break;
				case 1:
					headerSize = 2;
					if (size < 2)
					{
						if (error)
							*error = "Truncated RLE literals section";
						return false;
					}
					litSize = ReadUint16(data) >> 4U;
					break;
				case 3:
					headerSize = 3;
					if (size < 3)
					{
						if (error)
							*error = "Truncated RLE literals section";
						return false;
					}
					litSize = ReadUint24(data) >> 4U;
					break;
				}

				if (litSize > kBlockSizeMax)
				{
					if (error)
						*error = "Literals section is too large";
					return false;
				}
				if (headerSize + 1 > size)
				{
					if (error)
						*error = "Truncated RLE literals section";
					return false;
				}
				literals.assign(litSize, data[headerSize]);
				bytesRead = headerSize + 1;
				return true;
			}

			// The compressed literals section carries a Huffman coded stream.
			if (litType == SymbolEncodingType::Repeat && !context.hasHufTable)
			{
				if (error)
					*error = "No previous Huffman table to repeat";
				return false;
			}

			if (size < 5)
			{
				if (error)
					*error = "Truncated literals section";
				return false;
			}

			const std::uint32_t header = ReadUint32(data);

			// The size format determines the header size and whether the
			// literals use one or four Huffman streams.
			std::size_t headerSize = 0;
			std::size_t litSize = 0;
			std::size_t litCompressedSize = 0;
			bool useFourStreams = false;

			switch (literalSizeCode)
			{
			case 0:
			case 1:
				// 2 - 2 - 10 - 10. A size code of 0 uses four streams and a
				// size code of 1 uses a single stream.
				useFourStreams = (literalSizeCode == 0);
				headerSize = 3;
				litSize = (header >> 4U) & 0x3FFU;
				litCompressedSize = (header >> 14U) & 0x3FFU;
				break;
			case 2:
				// 2 - 2 - 14 - 14, always four streams.
				useFourStreams = true;
				headerSize = 4;
				litSize = (header >> 4U) & 0x3FFFU;
				litCompressedSize = header >> 18U;
				break;
			case 3:
			default:
				// 2 - 2 - 18 - 18, always four streams.
				useFourStreams = true;
				headerSize = 5;
				litSize = (header >> 4U) & 0x3FFFFU;
				litCompressedSize = (header >> 22U) + (static_cast<std::size_t>(data[4]) << 10U);
				break;
			}

			if (litSize > kBlockSizeMax)
			{
				if (error)
					*error = "Literals section is too large";
				return false;
			}
			if (litCompressedSize + headerSize > size)
			{
				if (error)
					*error = "Truncated literals section";
				return false;
			}
			if (useFourStreams && litSize < kMinLiteralsFor4Streams)
			{
				if (error)
					*error = "Literals section is too small for four streams";
				return false;
			}

			// Build (or reuse) the Huffman table. A freshly compressed
			// literals section carries the table description in front of the
			// Huffman coded stream; a repeated section reuses the table of the
			// previous block.
			const std::uint8_t* const compressedStart = data + headerSize;
			const std::size_t compressedSize = litCompressedSize;
			std::size_t huffmanBytes = 0;

			if (litType == SymbolEncodingType::FseCompressed)
			{
				HufDTable table;
				if (!ReadHufDTable(table, compressedStart, compressedSize, huffmanBytes, error))
					return false;
				context.hufTable = std::move(table);
				context.hasHufTable = true;
			}
			else if (!context.hasHufTable)
			{
				if (error)
					*error = "No Huffman table available";
				return false;
			}

			literals.assign(litSize, 0);
			if (litSize == 0)
			{
				bytesRead = headerSize + compressedSize;
				return true;
			}

			const std::uint8_t* const huffmanStart = compressedStart + huffmanBytes;
			const std::size_t huffmanSize = compressedSize - huffmanBytes;
			if (huffmanSize == 0)
			{
				if (error)
					*error = "Truncated Huffman literal block";
				return false;
			}

			if (useFourStreams)
			{
				if (!HufDecode4Streams(context.hufTable, huffmanStart, huffmanSize, literals.data(), litSize, error))
					return false;
			}
			else
			{
				if (!HufDecodeStream(context.hufTable, huffmanStart, huffmanSize, literals.data(), litSize, error))
					return false;
			}

			bytesRead = headerSize + compressedSize;
			return true;
		}

		// Decodes the sequences section and applies the sequences to the
		// output buffer.
		bool DecodeSequences(
			DecodeContext& context,
			const std::uint8_t* data,
			std::size_t size,
			const std::vector<std::uint8_t>& literals,
			std::size_t literalCount,
			std::vector<std::uint8_t>& output,
			std::string* error)
		{
			std::size_t nbSequences = 0;
			std::size_t headerBytes = 0;
			if (!DecodeSeqHeaders(context, nbSequences, data, size, headerBytes, error))
				return false;

			if (nbSequences == 0)
			{
				// Only literals.
				if (literalCount != literals.size())
				{
					if (error)
						*error = "Literal count mismatch";
					return false;
				}
				output.insert(output.end(), literals.begin(), literals.end());
				return true;
			}

			const std::uint8_t* const bitStreamStart = data + headerBytes;
			const std::size_t bitStreamSize = size - headerBytes;

			BitStream stream;
			if (!stream.Init(bitStreamStart, bitStreamSize))
			{
				if (error)
					*error = "Corrupt sequence bit stream";
				return false;
			}

			SeqState llState;
			SeqState ofState;
			SeqState mlState;
			InitSeqState(llState, stream, context.llTable);
			InitSeqState(ofState, stream, context.ofTable);
			InitSeqState(mlState, stream, context.mlTable);

			std::size_t prevOffset0 = context.prevOffset[0];
			std::size_t prevOffset1 = context.prevOffset[1];
			std::size_t prevOffset2 = context.prevOffset[2];

			const std::uint8_t* literalPtr = literals.data();
			const std::uint8_t* const literalLimit = literals.data() + literalCount;

			// The block size limit applies to the output produced by this
			// block, not to the whole frame.
			const std::size_t blockStart = output.size();

			for (std::size_t index = 0; index < nbSequences; ++index)
			{
				// The bit container is refilled before every sequence so that
				// enough bits are available for the offset, the lengths and
				// the state updates.
				stream.Reload();

				Sequence sequence;
				if (!DecodeSequence(
						llState,
						mlState,
						ofState,
						stream,
						prevOffset0,
						prevOffset1,
						prevOffset2,
						sequence,
						index + 1 == nbSequences,
						error))
					return false;

				const std::uint8_t* const literalEnd = literalPtr + sequence.literalLength;
				if (literalEnd > literalLimit)
				{
					if (error)
						*error = "Sequence reads past the literals";
					return false;
				}

				// Copy the literals.
				output.insert(output.end(), literalPtr, literalEnd);
				literalPtr = literalEnd;

				// Copy the match.
				if (sequence.offset == 0 || sequence.offset > output.size())
				{
					if (error)
						*error = "Sequence offset is invalid";
					return false;
				}
				const std::size_t matchStart = output.size() - sequence.offset;
				const std::size_t matchLength = sequence.matchLength;
				if (output.size() - blockStart + matchLength > kBlockSizeMax)
				{
					if (error)
						*error = "Sequence match exceeds the block size";
					return false;
				}
				output.resize(output.size() + matchLength);
				// The copy may overlap, so it has to be done byte by byte.
				for (std::size_t copy = 0; copy < matchLength; ++copy)
					output[output.size() - matchLength + copy] = output[matchStart + copy];
			}

			// Any remaining literals are copied verbatim.
			if (literalPtr != literalLimit)
				output.insert(output.end(), literalPtr, literalLimit);

			// The repeat offsets are carried over into the next block.
			context.prevOffset[0] = prevOffset0;
			context.prevOffset[1] = prevOffset1;
			context.prevOffset[2] = prevOffset2;

			return true;
		}

		// Decodes a single compressed block.
		bool DecodeCompressedBlock(
			DecodeContext& context, const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& output, std::string* error)
		{
			std::vector<std::uint8_t> literals;
			std::size_t literalBytes = 0;
			if (!DecodeLiterals(context, data, size, literals, literalBytes, error))
				return false;

			return DecodeSequences(context, data + literalBytes, size - literalBytes, literals, literals.size(), output, error);
		}

		// ------------------------------------------------------------------
		// Frame decoding.
		// ------------------------------------------------------------------
		struct FrameHeader
		{
			std::size_t headerSize = 0;
			std::uint64_t contentSize = 0;
			bool hasContentSize = false;
			bool checksumFlag = false;
			std::size_t blockSizeMax = kBlockSizeMax;
		};

		bool ReadFrameHeader(FrameHeader& header, const std::uint8_t* data, std::size_t size, std::string* error)
		{
			if (size < 6)
			{
				if (error)
					*error = "Truncated zstd frame header";
				return false;
			}

			const std::uint8_t descriptor = data[4];
			if ((descriptor & 0x08U) != 0)
			{
				if (error)
					*error = "Unsupported zstd frame header";
				return false;
			}

			const std::uint32_t dictIdSizeCode = descriptor & 3U;
			const bool checksumFlag = ((descriptor >> 2U) & 1U) != 0;
			const bool singleSegment = ((descriptor >> 5U) & 1U) != 0;
			const std::uint32_t contentSizeCode = descriptor >> 6U;

			std::size_t position = 5;
			std::size_t windowLog = 0;
			bool hasWindowLog = false;
			if (!singleSegment)
			{
				if (position >= size)
				{
					if (error)
						*error = "Truncated zstd frame header";
					return false;
				}
				const std::uint8_t windowByte = data[position++];
				windowLog = static_cast<std::size_t>(windowByte >> 3U) + 10U;
				hasWindowLog = true;
			}

			std::size_t dictIdSize = 0;
			switch (dictIdSizeCode)
			{
			case 0:
				dictIdSize = 0;
				break;
			case 1:
				dictIdSize = 1;
				break;
			case 2:
				dictIdSize = 2;
				break;
			default:
				dictIdSize = 4;
				break;
			}
			if (position + dictIdSize > size)
			{
				if (error)
					*error = "Truncated zstd frame header";
				return false;
			}
			position += dictIdSize;

			std::uint64_t contentSize = 0;
			bool hasContentSize = false;
			std::size_t contentSizeSize = 0;
			switch (contentSizeCode)
			{
			case 0:
				if (singleSegment)
				{
					if (position >= size)
					{
						if (error)
							*error = "Truncated zstd frame header";
						return false;
					}
					contentSize = data[position++];
					hasContentSize = true;
					contentSizeSize = 1;
				}
				break;
			case 1:
				if (position + 2 > size)
				{
					if (error)
						*error = "Truncated zstd frame header";
					return false;
				}
				contentSize = static_cast<std::uint64_t>(ReadUint16(data + position)) + 256U;
				position += 2;
				hasContentSize = true;
				contentSizeSize = 2;
				break;
			case 2:
				if (position + 4 > size)
				{
					if (error)
						*error = "Truncated zstd frame header";
					return false;
				}
				contentSize = ReadUint32(data + position);
				position += 4;
				hasContentSize = true;
				contentSizeSize = 4;
				break;
			default:
				if (position + 8 > size)
				{
					if (error)
						*error = "Truncated zstd frame header";
					return false;
				}
				contentSize = static_cast<std::uint64_t>(ReadUint32(data + position)) |
							  (static_cast<std::uint64_t>(ReadUint32(data + position + 4)) << 32U);
				position += 8;
				hasContentSize = true;
				contentSizeSize = 8;
				break;
			}
			(void)contentSizeSize;

			header.headerSize = position;
			header.contentSize = contentSize;
			header.hasContentSize = hasContentSize;
			header.checksumFlag = checksumFlag;

			if (singleSegment)
			{
				header.blockSizeMax = contentSize < kBlockSizeMax ? static_cast<std::size_t>(contentSize) : kBlockSizeMax;
				if (header.blockSizeMax == 0)
					header.blockSizeMax = 1;
			}
			else if (hasWindowLog)
			{
				std::size_t blockSize = static_cast<std::size_t>(1) << windowLog;
				header.blockSizeMax = std::min(blockSize, kBlockSizeMax);
			}

			return true;
		}
	} // namespace

	bool
	Decompress(const std::uint8_t* data, std::size_t size, std::size_t expectedSize, std::vector<std::uint8_t>& output, std::string* error)
	{
		output.clear();
		if (!data || size < 4)
		{
			if (error)
				*error = "zstd frame is too short";
			return false;
		}

		const std::uint32_t magic = ReadUint32(data);
		if ((magic & kSkippableMask) == kSkippableStart)
		{
			if (error)
				*error = "Skippable zstd frames are not supported";
			return false;
		}
		if (magic != kZstdMagic)
		{
			if (error)
				*error = "Invalid zstd frame magic";
			return false;
		}

		FrameHeader header;
		if (!ReadFrameHeader(header, data, size, error))
			return false;

		std::size_t position = header.headerSize;
		DecodeContext context;

		for (;;)
		{
			if (position + kBlockHeaderSize > size)
			{
				if (error)
					*error = "Truncated zstd block header";
				return false;
			}

			const std::uint32_t blockHeader = ReadUint24(data + position);
			const std::size_t blockSize = blockHeader >> 3U;
			const bool lastBlock = (blockHeader & 1U) != 0;
			const BlockType blockType = static_cast<BlockType>((blockHeader >> 1U) & 3U);
			position += kBlockHeaderSize;

			if (blockType == BlockType::Reserved)
			{
				if (error)
					*error = "Reserved zstd block type";
				return false;
			}
			if (position + blockSize > size)
			{
				if (error)
					*error = "Truncated zstd block";
				return false;
			}

			switch (blockType)
			{
			case BlockType::Raw:
				output.insert(output.end(), data + position, data + position + blockSize);
				break;

			case BlockType::Rle:
			{
				if (position >= size)
				{
					if (error)
						*error = "Truncated RLE zstd block";
					return false;
				}
				output.insert(output.end(), blockSize, data[position]);
				break;
			}

			case BlockType::Compressed:
			default:
				if (!DecodeCompressedBlock(context, data + position, blockSize, output, error))
					return false;
				break;
			}

			position += blockSize;

			if (lastBlock)
				break;
		}

		// The frame checksum is not verified; the depot chunk carries its own
		// Adler-32 checksum.
		if (header.checksumFlag)
			position += 4;

		if (expectedSize != 0 && output.size() != expectedSize)
		{
			if (error)
				*error =
					"The zstd frame decompressed to " + std::to_string(output.size()) + " bytes, expected " + std::to_string(expectedSize);
			return false;
		}
		if (header.hasContentSize && output.size() != header.contentSize)
		{
			if (error)
				*error = "The zstd frame size does not match its header";
			return false;
		}
		return true;
	}

	std::size_t GetFrameContentSize(const std::uint8_t* data, std::size_t size)
	{
		if (!data || size < 6)
			return 0;
		if (ReadUint32(data) != kZstdMagic)
			return 0;
		FrameHeader header;
		std::string error;
		if (!ReadFrameHeader(header, data, size, &error))
			return 0;
		return header.hasContentSize ? static_cast<std::size_t>(header.contentSize) : 0;
	}

} // namespace NS::Steam::Zstd
