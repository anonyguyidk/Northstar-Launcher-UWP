#pragma once

// Portable crypto primitives for the native Steam depot transport.
//
// The implementation is intentionally self-contained (no external crypto
// library) so the packaged UWP/AppContainer build and the host unit tests use
// exactly the same code paths. Entropy uses BCryptGenRandom on Windows and
// std::random_device elsewhere.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace NS::Steam::Crypto
{
	inline constexpr std::size_t kAesKeySize = 32;
	inline constexpr std::size_t kAesBlockSize = 16;
	inline constexpr std::size_t kSha1Size = 20;
	inline constexpr std::size_t kHmacSha1Size = 20;

	// AES-256, single block, no padding.
	bool Aes256EcbEncrypt(const std::uint8_t* key, const std::uint8_t* input, std::uint8_t* output);
	bool Aes256EcbDecrypt(const std::uint8_t* key, const std::uint8_t* input, std::uint8_t* output);

	// AES-256-CBC with PKCS#7 padding. The IV is supplied by the caller.
	bool Aes256CbcEncryptPkcs7(
		const std::uint8_t* key,
		const std::uint8_t* iv,
		const std::uint8_t* data,
		std::size_t size,
		std::vector<std::uint8_t>& output,
		std::string* error);
	bool Aes256CbcDecryptPkcs7(
		const std::uint8_t* key,
		const std::uint8_t* iv,
		const std::uint8_t* data,
		std::size_t size,
		std::vector<std::uint8_t>& output,
		std::string* error);

	void Sha1(const std::uint8_t* data, std::size_t size, std::uint8_t out[kSha1Size]);
	void HmacSha1(
		const std::uint8_t* key,
		std::size_t keySize,
		const std::uint8_t* data,
		std::size_t size,
		std::uint8_t out[kHmacSha1Size]);

	// Standard CRC-32 (zlib polynomial, reflected).
	std::uint32_t Crc32(const std::uint8_t* data, std::size_t size, std::uint32_t seed = 0);

	// Adler-32 using a zero seed (Steam chunk checksum; NOT zlib's seed of one).
	std::uint32_t Adler32Seed0(const std::uint8_t* data, std::size_t size);

	// RSA-OAEP-SHA1 encryption with a SubjectPublicKeyInfo DER public key.
	bool RsaOaepSha1Encrypt(
		const std::uint8_t* publicKeySpkiDer,
		std::size_t publicKeySize,
		const std::uint8_t* plaintext,
		std::size_t plaintextSize,
		std::vector<std::uint8_t>& ciphertext,
		std::string* error);

	std::string Base64Encode(const std::uint8_t* data, std::size_t size);
	bool Base64Decode(std::string_view text, std::vector<std::uint8_t>& output);

	bool ConstantTimeEquals(const std::uint8_t* left, const std::uint8_t* right, std::size_t size);

	std::vector<std::uint8_t> RandomBytes(std::size_t count);
} // namespace NS::Steam::Crypto
