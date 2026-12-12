// Self-contained LZMA1 (LZMA SDK) decoder.
//
// Steam's "VZa" chunk container stores a raw LZMA1 stream whose 5 byte
// properties header (1 byte lc/lp/pb + 4 byte dictionary size) is written by
// the VZip container. This decoder implements the classic LZMA range coder
// without any external dependency.

#include "steam_lzma.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace NS::Steam::Lzma
{
	namespace
	{
		constexpr std::uint32_t kNumPosBitsMax = 4;
		constexpr std::uint32_t kNumStates = 12;

		class RangeDecoder
		{
		public:
			bool Initialise(const std::uint8_t* data, std::size_t size)
			{
				m_data = data;
				m_size = size;
				m_position = 0;
				if (size < 5)
					return false;
				m_code = 0;
				m_range = 0xFFFFFFFFu;
				// The first byte must be zero.
				if (data[0] != 0)
					return false;
				m_position = 1;
				for (int index = 0; index < 4; ++index)
					m_code = (m_code << 8U) | NextByte();
				return true;
			}

			void Normalize()
			{
				if (m_range < (1u << 24U))
				{
					m_range <<= 8U;
					m_code = (m_code << 8U) | NextByte();
				}
			}

			std::uint32_t DecodeDirectBits(int count)
			{
				std::uint32_t result = 0;
				for (int index = 0; index < count; ++index)
				{
					m_range >>= 1U;
					m_code -= m_range;
					const std::uint32_t t = 0u - (m_code >> 31U);
					m_code += m_range & t;
					Normalize();
					result = (result << 1U) + (t + 1U);
				}
				return result;
			}

			std::uint32_t DecodeBit(std::uint16_t* probability)
			{
				m_range >>= 11U;
				const std::uint32_t bound = (static_cast<std::uint32_t>(*probability) * m_range) >> 11U;
				std::uint32_t symbol;
				if (m_code < bound)
				{
					symbol = 0;
					m_range = bound;
					*probability = static_cast<std::uint16_t>(*probability + ((2048U - *probability) >> 5U));
				}
				else
				{
					symbol = 1;
					m_code -= bound;
					m_range -= bound;
					*probability = static_cast<std::uint16_t>(*probability - (*probability >> 5U));
				}
				Normalize();
				return symbol;
			}

			bool IsFinishedOK() const { return m_code == 0; }

		private:
			std::uint32_t NextByte()
			{
				if (m_position >= m_size)
				{
					// Treat truncated input as zero padding so the decoder
					// terminates instead of reading out of bounds.
					++m_position;
					return 0;
				}
				return m_data[m_position++];
			}

			const std::uint8_t* m_data = nullptr;
			std::size_t m_size = 0;
			std::size_t m_position = 0;
			std::uint32_t m_range = 0;
			std::uint32_t m_code = 0;
		};

		// Base probability model: 11 bit probabilities.
		struct ProbabilityModel
		{
			std::array<std::uint16_t, 1 << (kNumPosBitsMax + 4)> m_litProbs {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_isMatch {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_isRep {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_isRepG0 {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_isRepG1 {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_isRepG2 {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_isRep0Long {};
			std::array<std::uint16_t, kNumStates * (1 << kNumPosBitsMax)> m_posSlot {};
			std::array<std::uint16_t, 4> m_specPos {};
			std::array<std::uint16_t, 114> m_align {};
			std::array<std::uint16_t, 1 << (kNumPosBitsMax + 4)> m_lenCoder {};
			std::array<std::uint16_t, 1 << (kNumPosBitsMax + 4)> m_repLenCoder {};

			// Len decoder.
			std::uint16_t m_lenChoice = 0;
			std::uint16_t m_lenChoice2 = 0;
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_lenLow {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_lenMid {};
			std::array<std::uint16_t, 256> m_lenHigh {};

			std::uint16_t m_repChoice = 0;
			std::uint16_t m_repChoice2 = 0;
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_repLow {};
			std::array<std::uint16_t, (1 << kNumPosBitsMax) * 8> m_repMid {};
			std::array<std::uint16_t, 256> m_repHigh {};
		};
	} // namespace

	bool Decode(
		const std::uint8_t* properties,
		std::size_t propertiesSize,
		const std::uint8_t* compressed,
		std::size_t compressedSize,
		std::size_t outputSize,
		std::vector<std::uint8_t>& output,
		std::string* error)
	{
		output.clear();
		if (!properties || propertiesSize < 5)
		{
			if (error)
				*error = "Invalid LZMA properties";
			return false;
		}

		const std::uint8_t propByte = properties[0];
		if (propByte >= 9 * 5 * 5)
		{
			if (error)
				*error = "Invalid LZMA properties byte";
			return false;
		}
		const std::uint32_t lc = propByte % 9;
		const std::uint32_t remainder = propByte / 9;
		const std::uint32_t lp = remainder % 5;
		const std::uint32_t pb = remainder / 5;
		if (lc > 8 || lp > 4 || pb > 4)
		{
			if (error)
				*error = "Invalid LZMA properties";
			return false;
		}

		RangeDecoder decoder;
		if (!decoder.Initialise(compressed, compressedSize))
		{
			if (error)
				*error = "Invalid LZMA stream header";
			return false;
		}

		// Probability model initialisation (all probabilities start at 1024).
		ProbabilityModel model;
		for (auto& value : model.m_litProbs)
			value = 1024;
		for (auto& value : model.m_isMatch)
			value = 1024;
		for (auto& value : model.m_isRep)
			value = 1024;
		for (auto& value : model.m_isRepG0)
			value = 1024;
		for (auto& value : model.m_isRepG1)
			value = 1024;
		for (auto& value : model.m_isRepG2)
			value = 1024;
		for (auto& value : model.m_isRep0Long)
			value = 1024;
		for (auto& value : model.m_posSlot)
			value = 1024;
		for (auto& value : model.m_specPos)
			value = 1024;
		for (auto& value : model.m_align)
			value = 1024;
		for (auto& value : model.m_lenCoder)
			value = 1024;
		for (auto& value : model.m_repLenCoder)
			value = 1024;
		model.m_lenChoice = 1024;
		model.m_lenChoice2 = 1024;
		model.m_repChoice = 1024;
		model.m_repChoice2 = 1024;
		for (auto& value : model.m_lenLow)
			value = 1024;
		for (auto& value : model.m_lenMid)
			value = 1024;
		for (auto& value : model.m_lenHigh)
			value = 1024;
		for (auto& value : model.m_repLow)
			value = 1024;
		for (auto& value : model.m_repMid)
			value = 1024;
		for (auto& value : model.m_repHigh)
			value = 1024;

		const std::uint32_t posStateMask = (1U << pb) - 1U;
		const std::uint32_t literalPosMask = (1U << lp) - 1U;

		auto decodeBitTree = [&](std::uint16_t* probs, int numBits) -> std::uint32_t
		{
			std::uint32_t m = 1;
			for (int index = 0; index < numBits; ++index)
				m = (m << 1U) + decoder.DecodeBit(&probs[m]);
			return m - (1U << numBits);
		};

		auto decodeBitTreeReverse = [&](std::uint16_t* probs, int numBits) -> std::uint32_t
		{
			std::uint32_t m = 1;
			std::uint32_t symbol = 0;
			for (int index = 0; index < numBits; ++index)
			{
				const std::uint32_t bit = decoder.DecodeBit(&probs[m]);
				m = (m << 1U) + bit;
				symbol |= bit << index;
			}
			return symbol;
		};

		auto decodeLength =
			[&](std::uint16_t& choice, std::uint16_t& choice2, std::uint16_t* low, std::uint16_t* mid, std::uint16_t* high) -> std::uint32_t
		{
			if (decoder.DecodeBit(&choice) == 0)
				return decodeBitTree(low, 3);
			if (decoder.DecodeBit(&choice2) == 0)
				return 8 + decodeBitTree(mid, 3);
			return 16 + decodeBitTree(high, 8);
		};

		output.reserve(outputSize);
		std::uint32_t state = 0;
		std::uint32_t rep0 = 0;
		std::uint32_t rep1 = 0;
		std::uint32_t rep2 = 0;
		std::uint32_t rep3 = 0;
		const std::uint64_t outputLimit = outputSize;

		while (output.size() < outputLimit)
		{
			const std::uint64_t totalPosition = output.size();
			const std::uint32_t posState = static_cast<std::uint32_t>(totalPosition & posStateMask);

			if (decoder.DecodeBit(&model.m_isMatch[(state << kNumPosBitsMax) + posState]) == 0)
			{
				// Literal.
				const std::uint8_t previousByte = output.empty() ? 0 : output.back();
				const std::uint32_t literalState =
					((static_cast<std::uint32_t>(totalPosition) & literalPosMask) << lc) + (previousByte >> (8 - lc));
				std::uint16_t* probs = &model.m_litProbs[0x300U * literalState];
				std::uint32_t symbol = 1;
				if (state >= 7)
				{
					std::uint8_t matchByte = output[output.size() - rep0 - 1];
					do
					{
						const std::uint32_t matchBit = (matchByte >> 7) & 1U;
						matchByte <<= 1U;
						const std::uint32_t bit = decoder.DecodeBit(&probs[((1U + matchBit) << 8U) + symbol]);
						symbol = (symbol << 1U) | bit;
						if (matchBit != bit)
						{
							while (symbol < 0x100U)
								symbol = (symbol << 1U) | decoder.DecodeBit(&probs[symbol]);
							break;
						}
					} while (symbol < 0x100U);
				}
				else
				{
					while (symbol < 0x100U)
						symbol = (symbol << 1U) | decoder.DecodeBit(&probs[symbol]);
				}
				output.push_back(static_cast<std::uint8_t>(symbol));
				state = state < 4 ? 0 : (state < 10 ? state - 3 : state - 6);
				continue;
			}

			std::uint32_t length;
			if (decoder.DecodeBit(&model.m_isRep[(state << kNumPosBitsMax) + posState]) != 0)
			{
				// Repeated match.
				if (output.empty())
				{
					if (error)
						*error = "Invalid LZMA stream: repeated match at the start";
					return false;
				}
				if (decoder.DecodeBit(&model.m_isRepG0[(state << kNumPosBitsMax) + posState]) == 0)
				{
					if (decoder.DecodeBit(&model.m_isRep0Long[(state << kNumPosBitsMax) + posState]) == 0)
					{
						state = state < 7 ? 9 : 11;
						output.push_back(output[output.size() - rep0 - 1]);
						continue;
					}
				}
				else
				{
					std::uint32_t distance;
					if (decoder.DecodeBit(&model.m_isRepG1[(state << kNumPosBitsMax) + posState]) == 0)
					{
						distance = rep1;
					}
					else
					{
						if (decoder.DecodeBit(&model.m_isRepG2[(state << kNumPosBitsMax) + posState]) == 0)
						{
							distance = rep2;
						}
						else
						{
							distance = rep3;
							rep3 = rep2;
						}
						rep2 = rep1;
					}
					rep1 = rep0;
					rep0 = distance;
				}
				length = decodeLength(model.m_repChoice, model.m_repChoice2, &model.m_repLow[0], &model.m_repMid[0], &model.m_repHigh[0]);
				length += 2;
				state = state < 7 ? 8 : 11;
			}
			else
			{
				// New match.
				rep3 = rep2;
				rep2 = rep1;
				rep1 = rep0;
				length = decodeLength(model.m_lenChoice, model.m_lenChoice2, &model.m_lenLow[0], &model.m_lenMid[0], &model.m_lenHigh[0]);
				state = state < 7 ? 7 : 10;

				const std::uint32_t lenToPosState = length < 4 ? length : 3;
				const std::uint32_t posSlot = decodeBitTree(&model.m_posSlot[(lenToPosState << kNumPosBitsMax) + posState], 6);
				if (posSlot < 4)
				{
					rep0 = posSlot;
				}
				else
				{
					const int numDirectBits = static_cast<int>((posSlot >> 1U) - 1U);
					std::uint32_t base = (2U | (posSlot & 1U)) << numDirectBits;
					if (posSlot < 14)
					{
						base += decodeBitTreeReverse(&model.m_specPos[base - posSlot], numDirectBits);
					}
					else
					{
						base += decoder.DecodeDirectBits(numDirectBits - 4) << 4U;
						base += decodeBitTreeReverse(&model.m_align[0], 4);
					}
					rep0 = base;
				}

				if (rep0 == 0xFFFFFFFFu)
				{
					// End-of-stream marker.
					break;
				}
				length += 2;
			}

			if (static_cast<std::uint64_t>(rep0) + 1 > output.size())
			{
				if (error)
					*error = "Invalid LZMA stream: distance exceeds the output window";
				return false;
			}

			std::size_t source = output.size() - rep0 - 1;
			for (std::uint32_t index = 0; index < length && output.size() < outputLimit; ++index)
				output.push_back(output[source + index]);
		}

		if (output.size() != outputLimit)
		{
			if (error)
				*error = "LZMA stream produced " + std::to_string(output.size()) + " bytes, expected " + std::to_string(outputLimit);
			return false;
		}
		return true;
	}

} // namespace NS::Steam::Lzma
