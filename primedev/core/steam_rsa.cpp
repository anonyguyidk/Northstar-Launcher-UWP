// Portable RSA-OAEP-SHA1 encryption.
//
// The packaged UWP build links bcrypt.lib, but this implementation is written
// without any platform crypto dependency so the exact same handshake code can
// be exercised by the host unit tests. Only public-key operations are needed:
// modular exponentiation with the Steam public key.

#include "steam_crypto.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <vector>

// SPKI parser used by both BCrypt (Windows) and portable (non-Windows) paths.
// Static linkage for TU-local visibility; identical logic on all platforms.
static bool ParseSubjectPublicKeyInfo(
    const std::uint8_t* der, std::size_t size,
    std::vector<std::uint8_t>& modulus,
    std::vector<std::uint8_t>& exponent)
{
    std::size_t position = 0;
    auto readTag = [&](std::uint8_t& tag, std::size_t& length) -> bool
    {
        if (position >= size)
            return false;
        tag = der[position++];
        if (position >= size)
            return false;
        const std::uint8_t first = der[position++];
        if ((first & 0x80U) == 0)
        {
            length = first;
            return true;
        }
        const std::size_t count = static_cast<std::size_t>(first & 0x7fU);
        if (count == 0 || count > 4 || position + count > size)
            return false;
        length = 0;
        for (std::size_t index = 0; index < count; ++index)
            length = (length << 8U) | der[position++];
        return true;
    };

    std::uint8_t tag = 0;
    std::size_t length = 0;
    if (!readTag(tag, length) || tag != 0x30U)
        return false;
    if (position + length > size)
        return false;

    // AlgorithmIdentifier
    if (!readTag(tag, length) || tag != 0x30U)
        return false;
    position += length;

    // BIT STRING
    if (!readTag(tag, length) || tag != 0x03U)
        return false;
    position += 1U; // unused bits
    if (!readTag(tag, length) || tag != 0x30U)
        return false;
    if (position + length > size)
        return false;

    auto readInteger = [&](std::vector<std::uint8_t>& value) -> bool
    {
        std::size_t intLength = 0;
        if (!readTag(tag, intLength) || tag != 0x02U)
            return false;
        if (intLength == 0 || position + intLength > size)
            return false;
        std::size_t offset = position;
        if (der[offset] == 0x00U)
            ++offset;
        value.assign(der + offset, der + position + intLength);
        position += intLength;
        return true;
    };

    return readInteger(modulus) && readInteger(exponent);
}


#if defined(_WIN32)
// On Windows/UWP, include windows.h first to get winnt.h before bcrypt.h,
// avoiding macro redefinitions and C++ 'override' keyword conflicts.
// STATUS_SUCCESS may not be exposed in UWP SDK; define if missing.
#include <windows.h>
#include <bcrypt.h>

// Undefine min/max macros from windows.h to allow std::min/std::max usage
#undef min
#undef max

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#endif
// BCrypt-based RSA-OAEP-SHA1 encryption for Windows/UWP.
// Uses the native CNG implementation which is known to be compatible with Steam CM.
static bool RsaOaepSha1Encrypt_BCrypt(
    const std::uint8_t* publicKeySpkiDer,
    std::size_t publicKeySize,
    const std::uint8_t* plaintext,
    std::size_t plaintextSize,
    std::vector<std::uint8_t>& ciphertext,
    std::string* error)
{
    if (!publicKeySpkiDer || publicKeySize == 0 || !plaintext)
    {
        if (error) *error = "Invalid RSA parameters";
        return false;
    }

    // Parse SPKI to extract modulus and exponent
    std::vector<std::uint8_t> modulusBytes;
    std::vector<std::uint8_t> exponentBytes;
    if (!ParseSubjectPublicKeyInfo(publicKeySpkiDer, publicKeySize, modulusBytes, exponentBytes))
    {
        if (error) *error = "Failed to parse Steam RSA public key";
        return false;
    }

    const std::size_t k = modulusBytes.size(); // 128 for 1024-bit
    const std::size_t hLen = 20; // SHA1
    if (plaintextSize + 2 * hLen + 1 > k)
    {
        if (error) *error = "Plaintext too large for RSA-OAEP";
        return false;
    }

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;

    // Open RSA algorithm provider
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_RSA_ALGORITHM, nullptr, 0) != STATUS_SUCCESS)
    {
        if (error) *error = "BCryptOpenAlgorithmProvider failed";
        return false;
    }

    // Build BCRYPT_RSAPUBLIC_BLOB = header + exponent (big-endian) + modulus (big-endian)
    std::vector<std::uint8_t> blob(sizeof(BCRYPT_RSAKEY_BLOB));
    BCRYPT_RSAKEY_BLOB* hdr = reinterpret_cast<BCRYPT_RSAKEY_BLOB*>(blob.data());
    hdr->Magic = BCRYPT_RSAPUBLIC_MAGIC;
    hdr->BitLength = static_cast<ULONG>(k * 8);
    hdr->cbPublicExp = static_cast<ULONG>(exponentBytes.size());
    hdr->cbModulus = static_cast<ULONG>(modulusBytes.size());
    hdr->cbPrime1 = 0;
    hdr->cbPrime2 = 0;

    // Exponent (big-endian)
    blob.insert(blob.end(), exponentBytes.begin(), exponentBytes.end());
    // Modulus (big-endian)
    blob.insert(blob.end(), modulusBytes.begin(), modulusBytes.end());

    // Import public key
    if (BCryptImportKeyPair(hAlg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &hKey,
                            blob.data(), static_cast<ULONG>(blob.size()), 0) != STATUS_SUCCESS)
    {
        if (error) *error = "BCryptImportKeyPair failed";
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return false;
    }

    // OAEP padding info: SHA1, empty label
    BCRYPT_OAEP_PADDING_INFO padInfo{};
    padInfo.pszAlgId = BCRYPT_SHA1_ALGORITHM;
    padInfo.pbLabel = nullptr;
    padInfo.cbLabel = 0;

    // Encrypt with OAEP
    ULONG resultSize = 0;
    NTSTATUS status = BCryptEncrypt(hKey,
                                    const_cast<PUCHAR>(plaintext),
                                    static_cast<ULONG>(plaintextSize),
                                    &padInfo,
                                    nullptr, 0,
                                    nullptr, 0,
                                    &resultSize,
                                    BCRYPT_PAD_OAEP);
    if (status != STATUS_SUCCESS)
    {
        if (error) *error = "BCryptEncrypt (query size) failed";
        BCryptDestroyKey(hKey);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return false;
    }

    ciphertext.resize(resultSize);
    ULONG got = 0;
    status = BCryptEncrypt(hKey,
                           const_cast<PUCHAR>(plaintext),
                           static_cast<ULONG>(plaintextSize),
                           &padInfo,
                           nullptr, 0,
                           ciphertext.data(), resultSize,
                           &got,
                           BCRYPT_PAD_OAEP);
    if (status != STATUS_SUCCESS)
    {
        if (error) *error = "BCryptEncrypt failed";
        BCryptDestroyKey(hKey);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return false;
    }

    ciphertext.resize(got);
    ok = true;

    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}
#endif // _WIN32

namespace NS::Steam::Crypto
{
	namespace
	{
		using BigUint = std::vector<std::uint32_t>; // little-endian limbs

		BigUint FromBytes(const std::uint8_t* data, std::size_t size)
		{
			BigUint value((size + 3U) / 4U, 0);
			for (std::size_t index = 0; index < size; ++index)
			{
				const std::size_t byteIndex = size - 1U - index;
				value[index / 4U] |= static_cast<std::uint32_t>(data[byteIndex]) << ((index % 4U) * 8U);
			}
			return value;
		}

		std::vector<std::uint8_t> ToBytes(const BigUint& value, std::size_t size)
		{
			std::vector<std::uint8_t> output(size, 0);
			for (std::size_t index = 0; index < size; ++index)
			{
				const std::size_t byteIndex = size - 1U - index;
				output[byteIndex] = static_cast<std::uint8_t>((value[index / 4U] >> ((index % 4U) * 8U)) & 0xffU);
			}
			return output;
		}

		void Trim(BigUint& value)
		{
			while (!value.empty() && value.back() == 0)
				value.pop_back();
		}

		int Compare(const BigUint& left, const BigUint& right)
		{
			const std::size_t leftSize = left.size();
			const std::size_t rightSize = right.size();
			if (leftSize != rightSize)
				return leftSize > rightSize ? 1 : -1;
			for (std::size_t index = leftSize; index > 0; --index)
			{
				const std::uint32_t leftValue = left[index - 1U];
				const std::uint32_t rightValue = right[index - 1U];
				if (leftValue != rightValue)
					return leftValue > rightValue ? 1 : -1;
			}
			return 0;
		}

		void ShiftLeftOne(BigUint& value)
		{
			std::uint32_t carry = 0;
			for (std::uint32_t& limb : value)
			{
				const std::uint32_t nextCarry = limb >> 31U;
				limb = (limb << 1U) | carry;
				carry = nextCarry;
			}
			if (carry != 0)
				value.push_back(carry);
		}

		bool SubtractInPlace(BigUint& left, const BigUint& right)
		{
			if (Compare(left, right) < 0)
				return false;
			std::int64_t borrow = 0;
			const std::size_t count = std::max(left.size(), right.size());
			for (std::size_t index = 0; index < count; ++index)
			{
				const std::uint32_t leftValue = index < left.size() ? left[index] : 0U;
				const std::uint32_t rightValue = index < right.size() ? right[index] : 0U;
				std::int64_t difference = static_cast<std::int64_t>(leftValue) - static_cast<std::int64_t>(rightValue) - borrow;
				if (difference < 0)
				{
					difference += (static_cast<std::int64_t>(1) << 32U);
					borrow = 1;
				}
				else
				{
					borrow = 0;
				}
				left[index] = static_cast<std::uint32_t>(difference);
			}
			Trim(left);
			return true;
		}

		BigUint Modulus(const BigUint& dividend, const BigUint& modulus)
		{
			BigUint dividend_copy = dividend;
			Trim(dividend_copy);
			if (Compare(dividend_copy, modulus) < 0)
				return dividend_copy;

			BigUint remainder;
			const BigUint& divisor = modulus;
			BigUint quotient(dividend_copy.size(), 0);
			const std::size_t bits = dividend_copy.size() * 32U;
			for (std::size_t index = bits; index > 0; --index)
			{
				const std::size_t bit = index - 1U;
				ShiftLeftOne(remainder);
				const std::size_t limb = bit / 32U;
				const std::size_t offset = bit % 32U;
				if (limb < dividend_copy.size() && ((dividend_copy[limb] >> offset) & 1U) != 0)
				{
					if (remainder.empty())
						remainder.push_back(1);
					else
						remainder[0] |= 1U;
				}
				if (Compare(remainder, divisor) >= 0)
				{
					SubtractInPlace(remainder, divisor);
					quotient[bit / 32U] |= (1U << (bit % 32U));
				}
			}
			(void)quotient;
			return remainder;
		}

		BigUint MultiplyMod(const BigUint& left, const BigUint& right, const BigUint& modulus)
		{
			BigUint product(left.size() + right.size(), 0);
			for (std::size_t leftIndex = 0; leftIndex < left.size(); ++leftIndex)
			{
				std::uint64_t carry = 0;
				for (std::size_t rightIndex = 0; rightIndex < right.size(); ++rightIndex)
				{
					const std::uint64_t productValue =
						static_cast<std::uint64_t>(left[leftIndex]) * right[rightIndex] + product[leftIndex + rightIndex] + carry;
					product[leftIndex + rightIndex] = static_cast<std::uint32_t>(productValue & 0xffffffffU);
					carry = productValue >> 32U;
				}
				std::size_t index = leftIndex + right.size();
				while (carry != 0)
				{
					if (index >= product.size())
						product.push_back(0);
					const std::uint64_t sum = static_cast<std::uint64_t>(product[index]) + carry;
					product[index] = static_cast<std::uint32_t>(sum & 0xffffffffU);
					carry = sum >> 32U;
					++index;
				}
			}
			Trim(product);
			BigUint result = Modulus(product, modulus);
			return result;
		}

		BigUint ModPow(const BigUint& base, const BigUint& exponent, const BigUint& modulus)
		{
			BigUint result {1U};
			BigUint current = Modulus(base, modulus);
			BigUint power = exponent;
			Trim(power);
			for (std::size_t index = 0; index < power.size(); ++index)
			{
				for (int bit = 0; bit < 32; ++bit)
				{
					if (((power[index] >> bit) & 1U) != 0)
					{
						result = MultiplyMod(result, current, modulus);
					}
					current = MultiplyMod(current, current, modulus);
				}
			}
			return result;
		}

		void Mgf1(const std::uint8_t* seed, std::size_t seedSize, std::uint8_t* mask, std::size_t maskSize)
		{
			std::vector<std::uint8_t> digest(Crypto::kSha1Size);
			std::uint8_t counter[4] {0, 0, 0, 0};
			std::size_t offset = 0;
			while (offset < maskSize)
			{
				std::vector<std::uint8_t> buffer;
				buffer.reserve(seedSize + 4U);
				buffer.insert(buffer.end(), seed, seed + seedSize);
				buffer.insert(buffer.end(), counter, counter + 4);
				Sha1(buffer.data(), buffer.size(), digest.data());

				const std::size_t count = std::min(maskSize - offset, static_cast<std::size_t>(Crypto::kSha1Size));
				std::memcpy(mask + offset, digest.data(), count);
				offset += count;
				for (int index = 3; index >= 0; --index)
				{
					if (++counter[index] != 0)
						break;
				}
			}
		}
	} // namespace

	bool RsaOaepSha1Encrypt(
		const std::uint8_t* publicKeySpkiDer,
		std::size_t publicKeySize,
		const std::uint8_t* plaintext,
		std::size_t plaintextSize,
		std::vector<std::uint8_t>& ciphertext,
		std::string* error)
	{
#if defined(_WIN32)
		// Use native BCrypt OAEP on Windows/UWP for Steam CM compatibility
		return RsaOaepSha1Encrypt_BCrypt(publicKeySpkiDer, publicKeySize, plaintext, plaintextSize, ciphertext, error);
#else
		if (!publicKeySpkiDer || publicKeySize == 0 || !plaintext)
		{
			if (error)
				*error = "Invalid RSA parameters";
			return false;
		}

		std::vector<std::uint8_t> modulusBytes;
		std::vector<std::uint8_t> exponentBytes;
		if (!ParseSubjectPublicKeyInfo(publicKeySpkiDer, publicKeySize, modulusBytes, exponentBytes))
		{
			if (error)
				*error = "Failed to parse Steam RSA public key";
			return false;
		}

		const std::size_t k = modulusBytes.size();
		const std::size_t hLen = Crypto::kSha1Size;
		if (plaintextSize + 2U * hLen + 1U > k)
		{
			if (error)
				*error = "Plaintext too large for RSA-OAEP";
			return false;
		}

		// EME-OAEP encoding with an empty label (RFC 3447 Section 7.1.1).
		// 1. lHash = Hash(L) where L is the empty label.
		const std::vector<std::uint8_t> random = RandomBytes(hLen); // seed
		std::vector<std::uint8_t> labelHash(hLen);
		Sha1(nullptr, 0, labelHash.data());

		// 2. DB = lHash || PS || 0x01 || M
		std::vector<std::uint8_t> db(k - hLen - 1U, 0);
		std::memcpy(db.data(), labelHash.data(), hLen);
		// The 0x01 separator goes immediately before the message M.
		// db.size() = k - hLen - 1. Message occupies the last plaintextSize bytes.
		// So separator index = db.size() - plaintextSize - 1.
		db[db.size() - plaintextSize - 1U] = 0x01U;
		std::memcpy(db.data() + db.size() - plaintextSize, plaintext, plaintextSize);

		// 3. dbMask = MGF1(seed, k - hLen - 1)
		std::vector<std::uint8_t> dbMask(k - hLen - 1U);
		Mgf1(random.data(), random.size(), dbMask.data(), dbMask.size());

		// 4. maskedDB = DB XOR dbMask
		for (std::size_t index = 0; index < dbMask.size(); ++index)
			db[index] ^= dbMask[index];

		// 5. seedMask = MGF1(maskedDB, hLen)
		std::vector<std::uint8_t> seedMask(hLen);
		Mgf1(db.data(), db.size(), seedMask.data(), hLen);

		// 6. maskedSeed = seed XOR seedMask
		std::vector<std::uint8_t> maskedSeed(hLen);
		for (std::size_t index = 0; index < hLen; ++index)
			maskedSeed[index] = random[index] ^ seedMask[index];

		// 7. EM = 0x00 || maskedSeed || maskedDB
		std::vector<std::uint8_t> encoded(k, 0);
		encoded[0] = 0x00U;
		std::memcpy(encoded.data() + 1, maskedSeed.data(), hLen);
		std::memcpy(encoded.data() + 1 + hLen, db.data(), db.size());

		const BigUint modulus = FromBytes(modulusBytes.data(), modulusBytes.size());
		const BigUint exponent = FromBytes(exponentBytes.data(), exponentBytes.size());
		const BigUint message = FromBytes(encoded.data(), encoded.size());
		const BigUint encrypted = ModPow(message, exponent, modulus);
		ciphertext = ToBytes(encrypted, k);
		return true;
#endif // _WIN32
	}

} // namespace NS::Steam::Crypto
