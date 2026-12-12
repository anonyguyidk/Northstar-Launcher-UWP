#include "steam_crypto.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <random>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

namespace NS::Steam::Crypto
{
	namespace
	{
		// ------------------------------------------------------------------
		// AES-256 (FIPS-197) block implementation.
		// ------------------------------------------------------------------
		inline std::uint8_t Xtime(std::uint8_t value) { return static_cast<std::uint8_t>((value << 1U) ^ ((value & 0x80U) ? 0x1bU : 0x00U)); }

		std::uint8_t Gmul(std::uint8_t a, std::uint8_t b)
		{
			std::uint8_t result = 0;
			while (b != 0)
			{
				if ((b & 1U) != 0)
					result ^= a;
				a = Xtime(a);
				b >>= 1U;
			}
			return result;
		}

		struct Aes256Context
		{
			std::array<std::uint8_t, 240> roundKeys {};
			std::uint8_t sbox[256] {};
			std::uint8_t inverseSbox[256] {};
		};

		void BuildSboxes(Aes256Context& context)
		{
			// Multiplicative inverse table in GF(2^8) followed by the FIPS-197 affine transform.
			std::uint8_t inverse[256] {};
			inverse[0] = 0;
			for (int value = 1; value < 256; ++value)
			{
				for (int candidate = 1; candidate < 256; ++candidate)
				{
					if (Gmul(static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(candidate)) == 1)
					{
						inverse[value] = static_cast<std::uint8_t>(candidate);
						break;
					}
				}
			}

			auto rotateLeft = [](std::uint8_t value, int bits) -> std::uint8_t {
				return static_cast<std::uint8_t>(((value << bits) | (value >> (8 - bits))) & 0xffU);
			};

			for (int value = 0; value < 256; ++value)
			{
				const std::uint8_t base = inverse[value];
				const std::uint8_t result = static_cast<std::uint8_t>(
					base ^ rotateLeft(base, 1) ^ rotateLeft(base, 2) ^ rotateLeft(base, 3) ^ rotateLeft(base, 4) ^ 0x63U);
				context.sbox[value] = result;
				context.inverseSbox[result] = static_cast<std::uint8_t>(value);
			}
		}

		void ExpandKey(Aes256Context& context, const std::uint8_t* key)
		{
			constexpr int kNk = 8;
			constexpr int kNr = 14;
			constexpr std::array<std::uint8_t, 7> kRcon {0x01U, 0x02U, 0x04U, 0x08U, 0x10U, 0x20U, 0x40U};
			std::array<std::uint8_t, 4> temp {};

			std::memcpy(context.roundKeys.data(), key, 32);
			for (int word = kNk; word < 4 * (kNr + 1); ++word)
			{
				std::memcpy(temp.data(), context.roundKeys.data() + (word - 1) * 4, 4);
				if ((word % kNk) == 0)
				{
					const std::uint8_t rotated = temp[0];
					temp[0] = static_cast<std::uint8_t>(context.sbox[temp[1]] ^ kRcon[static_cast<std::size_t>(word / kNk - 1)]);
					temp[1] = context.sbox[temp[2]];
					temp[2] = context.sbox[temp[3]];
					temp[3] = context.sbox[rotated];
				}
				else if ((word % kNk) == 4)
				{
					for (int index = 0; index < 4; ++index)
						temp[index] = context.sbox[temp[index]];
				}
				for (int index = 0; index < 4; ++index)
					context.roundKeys[static_cast<std::size_t>(word * 4 + index)] =
						static_cast<std::uint8_t>(context.roundKeys[(word - kNk) * 4 + index] ^ temp[index]);
			}
		}

		void AddRoundKey(const Aes256Context& context, std::uint8_t* state, int round)
		{
			for (int index = 0; index < 16; ++index)
				state[index] ^= context.roundKeys[static_cast<std::size_t>(round * 16 + index)];
		}

		void EncryptBlock(const Aes256Context& context, std::uint8_t* state)
		{
			constexpr int kNr = 14;
			AddRoundKey(context, state, 0);
			for (int round = 1; round <= kNr; ++round)
			{
				for (int index = 0; index < 16; ++index)
					state[index] = context.sbox[state[index]];

				// ShiftRows (state is column-major: state[column * 4 + row])
				std::uint8_t temp[16];
				for (int column = 0; column < 4; ++column)
				{
					for (int row = 0; row < 4; ++row)
						temp[column * 4 + row] = state[((column + row) % 4) * 4 + row];
				}
				std::memcpy(state, temp, 16);

				if (round != kNr)
				{
					for (int column = 0; column < 4; ++column)
					{
						std::uint8_t* c = state + column * 4;
						const std::uint8_t a0 = c[0];
						const std::uint8_t a1 = c[1];
						const std::uint8_t a2 = c[2];
						const std::uint8_t a3 = c[3];
						c[0] = static_cast<std::uint8_t>(Gmul(a0, 2) ^ Gmul(a1, 3) ^ a2 ^ a3);
						c[1] = static_cast<std::uint8_t>(a0 ^ Gmul(a1, 2) ^ Gmul(a2, 3) ^ a3);
						c[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ Gmul(a2, 2) ^ Gmul(a3, 3));
						c[3] = static_cast<std::uint8_t>(Gmul(a0, 3) ^ a1 ^ a2 ^ Gmul(a3, 2));
					}
				}
				AddRoundKey(context, state, round);
			}
		}

		void DecryptBlock(const Aes256Context& context, std::uint8_t* state)
		{
			constexpr int kNr = 14;
			AddRoundKey(context, state, kNr);
			for (int round = kNr - 1; round >= 0; --round)
			{
				// InvShiftRows
				std::uint8_t temp[16];
				for (int column = 0; column < 4; ++column)
				{
					for (int row = 0; row < 4; ++row)
						temp[((column + row) % 4) * 4 + row] = state[column * 4 + row];
				}
				std::memcpy(state, temp, 16);

				for (int index = 0; index < 16; ++index)
					state[index] = context.inverseSbox[state[index]];

				AddRoundKey(context, state, round);

				if (round != 0)
				{
					for (int column = 0; column < 4; ++column)
					{
						std::uint8_t* c = state + column * 4;
						const std::uint8_t a0 = c[0];
						const std::uint8_t a1 = c[1];
						const std::uint8_t a2 = c[2];
						const std::uint8_t a3 = c[3];
						c[0] = static_cast<std::uint8_t>(Gmul(a0, 14) ^ Gmul(a1, 11) ^ Gmul(a2, 13) ^ Gmul(a3, 9));
						c[1] = static_cast<std::uint8_t>(Gmul(a0, 9) ^ Gmul(a1, 14) ^ Gmul(a2, 11) ^ Gmul(a3, 13));
						c[2] = static_cast<std::uint8_t>(Gmul(a0, 13) ^ Gmul(a1, 9) ^ Gmul(a2, 14) ^ Gmul(a3, 11));
						c[3] = static_cast<std::uint8_t>(Gmul(a0, 11) ^ Gmul(a1, 13) ^ Gmul(a2, 9) ^ Gmul(a3, 14));
					}
				}
			}
		}

		// ------------------------------------------------------------------
		// SHA-1
		// ------------------------------------------------------------------
		std::uint32_t RotateLeft(std::uint32_t value, int bits) { return (value << bits) | (value >> (32 - bits)); }

		void Sha1Transform(std::uint32_t state[5], const std::uint8_t block[64])
		{
			std::uint32_t words[80];
			for (int index = 0; index < 16; ++index)
			{
				words[index] = (static_cast<std::uint32_t>(block[index * 4]) << 24U) |
							   (static_cast<std::uint32_t>(block[index * 4 + 1]) << 16U) |
							   (static_cast<std::uint32_t>(block[index * 4 + 2]) << 8U) |
							   static_cast<std::uint32_t>(block[index * 4 + 3]);
			}
			for (int index = 16; index < 80; ++index)
				words[index] = RotateLeft(words[index - 3] ^ words[index - 8] ^ words[index - 14] ^ words[index - 16], 1);

			std::uint32_t a = state[0];
			std::uint32_t b = state[1];
			std::uint32_t c = state[2];
			std::uint32_t d = state[3];
			std::uint32_t e = state[4];

			for (int index = 0; index < 80; ++index)
			{
				std::uint32_t f = 0;
				std::uint32_t k = 0;
				if (index < 20)
				{
					f = (b & c) | ((~b) & d);
					k = 0x5a827999U;
				}
				else if (index < 40)
				{
					f = b ^ c ^ d;
					k = 0x6ed9eba1U;
				}
				else if (index < 60)
				{
					f = (b & c) | (b & d) | (c & d);
					k = 0x8f1bbcdcU;
				}
				else
				{
					f = b ^ c ^ d;
					k = 0xca62c1d6U;
				}
				const std::uint32_t temp = RotateLeft(a, 5) + f + e + k + words[index];
				e = d;
				d = c;
				c = RotateLeft(b, 30);
				b = a;
				a = temp;
			}

			state[0] += a;
			state[1] += b;
			state[2] += c;
			state[3] += d;
			state[4] += e;
		}

		std::array<std::uint32_t, 256> BuildCrcTable()
		{
			std::array<std::uint32_t, 256> table {};
			for (std::uint32_t index = 0; index < 256; ++index)
			{
				std::uint32_t value = index;
				for (int bit = 0; bit < 8; ++bit)
					value = (value & 1U) ? (0xedb88320U ^ (value >> 1U)) : (value >> 1U);
				table[index] = value;
			}
			return table;
		}

		const std::array<std::uint32_t, 256>& CrcTable()
		{
			static const std::array<std::uint32_t, 256> table = BuildCrcTable();
			return table;
		}

		const char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

		int Base64Index(char character)
		{
			if (character >= 'A' && character <= 'Z')
				return character - 'A';
			if (character >= 'a' && character <= 'z')
				return character - 'a' + 26;
			if (character >= '0' && character <= '9')
				return character - '0' + 52;
			if (character == '+')
				return 62;
			if (character == '/')
				return 63;
			return -1;
		}
	} // namespace

	bool Aes256EcbEncrypt(const std::uint8_t* key, const std::uint8_t* input, std::uint8_t* output)
	{
		if (!key || !input || !output)
			return false;
		Aes256Context context;
		BuildSboxes(context);
		ExpandKey(context, key);
		std::memcpy(output, input, 16);
		EncryptBlock(context, output);
		return true;
	}

	bool Aes256EcbDecrypt(const std::uint8_t* key, const std::uint8_t* input, std::uint8_t* output)
	{
		if (!key || !input || !output)
			return false;
		Aes256Context context;
		BuildSboxes(context);
		ExpandKey(context, key);
		std::memcpy(output, input, 16);
		DecryptBlock(context, output);
		return true;
	}

	bool Aes256CbcEncryptPkcs7(
		const std::uint8_t* key,
		const std::uint8_t* iv,
		const std::uint8_t* data,
		std::size_t size,
		std::vector<std::uint8_t>& output,
		std::string* error)
	{
		if (!key || !iv || (size > 0 && !data))
		{
			if (error)
				*error = "Invalid AES-CBC parameters";
			return false;
		}
		Aes256Context context;
		BuildSboxes(context);
		ExpandKey(context, key);

		const std::size_t padded = ((size / 16U) + 1U) * 16U;
		output.assign(padded, 0);
		if (size > 0)
			std::memcpy(output.data(), data, size);
		const std::uint8_t pad = static_cast<std::uint8_t>(padded - size);
		for (std::size_t index = size; index < padded; ++index)
			output[index] = pad;

		std::uint8_t previous[16];
		std::memcpy(previous, iv, 16);
		for (std::size_t offset = 0; offset < padded; offset += 16)
		{
			std::uint8_t block[16];
			for (int index = 0; index < 16; ++index)
				block[index] = static_cast<std::uint8_t>(output[offset + static_cast<std::size_t>(index)] ^ previous[index]);
			EncryptBlock(context, block);
			std::memcpy(output.data() + offset, block, 16);
			std::memcpy(previous, block, 16);
		}
		return true;
	}

	bool Aes256CbcDecryptPkcs7(
		const std::uint8_t* key,
		const std::uint8_t* iv,
		const std::uint8_t* data,
		std::size_t size,
		std::vector<std::uint8_t>& output,
		std::string* error)
	{
		if (!key || !iv || !data || size == 0 || (size % 16U) != 0)
		{
			if (error)
				*error = "Invalid AES-CBC ciphertext";
			return false;
		}
		Aes256Context context;
		BuildSboxes(context);
		ExpandKey(context, key);

		std::vector<std::uint8_t> plain(size);
		std::uint8_t previous[16];
		std::memcpy(previous, iv, 16);
		for (std::size_t offset = 0; offset < size; offset += 16)
		{
			std::uint8_t block[16];
			std::memcpy(block, data + offset, 16);
			DecryptBlock(context, block);
			for (int index = 0; index < 16; ++index)
				plain[offset + static_cast<std::size_t>(index)] = static_cast<std::uint8_t>(block[index] ^ previous[index]);
			std::memcpy(previous, data + offset, 16);
		}

		const std::uint8_t pad = plain.back();
		if (pad == 0 || pad > 16 || static_cast<std::size_t>(pad) > plain.size())
		{
			if (error)
				*error = "Invalid PKCS#7 padding";
			return false;
		}
		for (std::size_t index = plain.size() - pad; index < plain.size(); ++index)
		{
			if (plain[index] != pad)
			{
				if (error)
					*error = "Invalid PKCS#7 padding";
				return false;
			}
		}
		plain.resize(plain.size() - pad);
		output = std::move(plain);
		return true;
	}

	void Sha1(const std::uint8_t* data, std::size_t size, std::uint8_t out[kSha1Size])
	{
		std::uint32_t state[5] = {0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U, 0xc3d2e1f0U};
		std::size_t offset = 0;
		while (offset + 64U <= size)
		{
			Sha1Transform(state, data + offset);
			offset += 64U;
		}

		std::uint8_t tail[128] {};
		const std::size_t remaining = size - offset;
		if (remaining > 0 && data != nullptr)
			std::memcpy(tail, data + offset, remaining);
		tail[remaining] = 0x80U;
		std::size_t tailSize = (remaining + 1U <= 56U) ? 64U : 128U;
		const std::uint64_t bitLength = static_cast<std::uint64_t>(size) * 8U;
		for (int index = 0; index < 8; ++index)
			tail[tailSize - 1U - static_cast<std::size_t>(index)] = static_cast<std::uint8_t>((bitLength >> (index * 8)) & 0xffU);
		for (std::size_t block = 0; block < tailSize; block += 64U)
			Sha1Transform(state, tail + block);

		for (int index = 0; index < 5; ++index)
		{
			out[index * 4] = static_cast<std::uint8_t>((state[index] >> 24U) & 0xffU);
			out[index * 4 + 1] = static_cast<std::uint8_t>((state[index] >> 16U) & 0xffU);
			out[index * 4 + 2] = static_cast<std::uint8_t>((state[index] >> 8U) & 0xffU);
			out[index * 4 + 3] = static_cast<std::uint8_t>(state[index] & 0xffU);
		}
	}

	void HmacSha1(
		const std::uint8_t* key,
		std::size_t keySize,
		const std::uint8_t* data,
		std::size_t size,
		std::uint8_t out[kHmacSha1Size])
	{
		std::array<std::uint8_t, 64> paddedKey {};
		if (keySize > 64)
		{
			Sha1(key, keySize, paddedKey.data());
		}
		else if (keySize > 0 && key != nullptr)
		{
			std::memcpy(paddedKey.data(), key, keySize);
		}

		std::array<std::uint8_t, 64> innerPad {};
		std::array<std::uint8_t, 64> outerPad {};
		for (std::size_t index = 0; index < 64; ++index)
		{
			innerPad[index] = static_cast<std::uint8_t>(paddedKey[index] ^ 0x36U);
			outerPad[index] = static_cast<std::uint8_t>(paddedKey[index] ^ 0x5cU);
		}

		std::vector<std::uint8_t> inner;
		inner.reserve(64U + size);
		inner.insert(inner.end(), innerPad.begin(), innerPad.end());
		if (size > 0 && data != nullptr)
			inner.insert(inner.end(), data, data + size);

		std::uint8_t innerHash[kSha1Size];
		Sha1(inner.data(), inner.size(), innerHash);

		std::array<std::uint8_t, 84> outer {};
		std::memcpy(outer.data(), outerPad.data(), 64);
		std::memcpy(outer.data() + 64, innerHash, kSha1Size);
		Sha1(outer.data(), outer.size(), out);
	}

	std::uint32_t Crc32(const std::uint8_t* data, std::size_t size, std::uint32_t seed)
	{
		const auto& table = CrcTable();
		std::uint32_t crc = seed ^ 0xffffffffU;
		for (std::size_t index = 0; index < size; ++index)
			crc = table[(crc ^ data[index]) & 0xffU] ^ (crc >> 8U);
		return crc ^ 0xffffffffU;
	}

	std::uint32_t Adler32Seed0(const std::uint8_t* data, std::size_t size)
	{
		constexpr std::uint32_t kBase = 65521U;
		constexpr std::size_t kNMax = 5552U;
		std::uint32_t s1 = 0;
		std::uint32_t s2 = 0;
		std::size_t offset = 0;
		while (offset < size)
		{
			const std::size_t count = (std::min)(kNMax, size - offset);
			for (std::size_t index = 0; index < count; ++index)
			{
				s1 += data[offset + index];
				s2 += s1;
			}
			s1 %= kBase;
			s2 %= kBase;
			offset += count;
		}
		return (s2 << 16U) | s1;
	}

	bool ConstantTimeEquals(const std::uint8_t* left, const std::uint8_t* right, std::size_t size)
	{
		if (!left || !right)
			return false;
		std::uint8_t difference = 0;
		for (std::size_t index = 0; index < size; ++index)
			difference |= static_cast<std::uint8_t>(left[index] ^ right[index]);
		return difference == 0;
	}

	std::string Base64Encode(const std::uint8_t* data, std::size_t size)
	{
		std::string output;
		output.reserve(((size + 2U) / 3U) * 4U);
		std::size_t index = 0;
		while (index + 3U <= size)
		{
			const std::uint32_t triple = (static_cast<std::uint32_t>(data[index]) << 16U) |
										(static_cast<std::uint32_t>(data[index + 1]) << 8U) | static_cast<std::uint32_t>(data[index + 2]);
			output.push_back(kBase64Alphabet[(triple >> 18U) & 0x3fU]);
			output.push_back(kBase64Alphabet[(triple >> 12U) & 0x3fU]);
			output.push_back(kBase64Alphabet[(triple >> 6U) & 0x3fU]);
			output.push_back(kBase64Alphabet[triple & 0x3fU]);
			index += 3U;
		}
		const std::size_t remaining = size - index;
		if (remaining == 1)
		{
			const std::uint32_t triple = static_cast<std::uint32_t>(data[index]) << 16U;
			output.push_back(kBase64Alphabet[(triple >> 18U) & 0x3fU]);
			output.push_back(kBase64Alphabet[(triple >> 12U) & 0x3fU]);
			output.push_back('=');
			output.push_back('=');
		}
		else if (remaining == 2)
		{
			const std::uint32_t triple =
				(static_cast<std::uint32_t>(data[index]) << 16U) | (static_cast<std::uint32_t>(data[index + 1]) << 8U);
			output.push_back(kBase64Alphabet[(triple >> 18U) & 0x3fU]);
			output.push_back(kBase64Alphabet[(triple >> 12U) & 0x3fU]);
			output.push_back(kBase64Alphabet[(triple >> 6U) & 0x3fU]);
			output.push_back('=');
		}
		return output;
	}

	bool Base64Decode(std::string_view text, std::vector<std::uint8_t>& output)
	{
		output.clear();
		if (text.size() % 4U != 0)
			return false;
		output.reserve((text.size() / 4U) * 3U);
		for (std::size_t index = 0; index < text.size(); index += 4U)
		{
			int values[4];
			int padding = 0;
			for (int part = 0; part < 4; ++part)
			{
				const char character = text[index + static_cast<std::size_t>(part)];
				if (character == '=')
				{
					values[part] = 0;
					++padding;
					continue;
				}
				if (padding > 0)
					return false;
				values[part] = Base64Index(character);
				if (values[part] < 0)
					return false;
			}
			const std::uint32_t triple = (static_cast<std::uint32_t>(values[0]) << 18U) |
										(static_cast<std::uint32_t>(values[1]) << 12U) |
										(static_cast<std::uint32_t>(values[2]) << 6U) | static_cast<std::uint32_t>(values[3]);
			output.push_back(static_cast<std::uint8_t>((triple >> 16U) & 0xffU));
			if (padding < 2)
				output.push_back(static_cast<std::uint8_t>((triple >> 8U) & 0xffU));
			if (padding < 1)
				output.push_back(static_cast<std::uint8_t>(triple & 0xffU));
		}
		return true;
	}

	std::vector<std::uint8_t> RandomBytes(std::size_t count)
	{
		std::vector<std::uint8_t> result(count);
#if defined(_WIN32)
		if (count > 0)
		{
			BCryptGenRandom(nullptr, result.data(), static_cast<ULONG>(count), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		}
#else
		std::random_device device;
		for (std::size_t index = 0; index < count; ++index)
			result[index] = static_cast<std::uint8_t>(device());
#endif
		return result;
	}

} // namespace NS::Steam::Crypto
