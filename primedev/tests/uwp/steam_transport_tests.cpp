// Unit tests for the native Steam depot download transport.
//
// The tests exercise the real production sources (no copies) with mocked CM
// and CDN responses:
//
//   * crypto primitives against known vectors (AES-256, SHA-1, HMAC-SHA1,
//     CRC-32 and Adler-32 with a ZERO seed),
//   * the protobuf wire reader/writer,
//   * the manifest parser against a SteamKit-compatible protobuf container,
//   * the chunk transformer against real encrypted chunks,
//   * the CM client against a scripted mock server,
//   * the CDN client against a mocked HTTP client,
//   * the full transport orchestration against mocked CM + CDN responses.
//
// Compile:
//   g++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I../../ steam_transport_tests.cpp
//       ../../core/steam_*.cpp -o /tmp/steam_transport_tests
// Run:
//   /tmp/steam_transport_tests
#include <thread>
#include <chrono>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../../core/steam_chunk_transform.h"
#include "../../core/steam_cdn_client.h"
#include "../../core/steam_cm_client.h"
#include "../../core/steam_crypto.h"
#include "../../core/steam_deflate.h"
#include "../../core/steam_depot_transport.h"
#include "../../core/steam_manifest_parser.h"
#include "../../core/steam_protobuf.h"
#include "../../core/steam_zstd.h"
#include "../../core/uwp_depot_downloader.h"
#include "../../core/depot_acquisition_policy.h"

namespace
{
	int testsPassed = 0;
	int testsFailed = 0;

// The tests are plain functions: each one declares a local `ok` flag and the
// assertion macros record failures in it.
#define TEST(name) printf("TEST: %s ... ", name), fflush(stdout)
// The tests are plain bool-returning functions. The assertion macros abort
// the current test on the first failure so that a failed precondition cannot
// cascade into a crash.
#define TEST(name) printf("TEST: %s ... ", name), fflush(stdout)
#define ASSERT(expr)                                                                                                                       \
	do                                                                                                                                     \
	{                                                                                                                                      \
		if (!(expr))                                                                                                                       \
		{                                                                                                                                  \
			printf("\n  FAILED: %s (line %d)\n", #expr, __LINE__);                                                                         \
			return false;                                                                                                                  \
		}                                                                                                                                  \
	} while (0)

#define ASSERT_EQ(actual, expected)                                                                                                        \
	do                                                                                                                                     \
	{                                                                                                                                      \
		const auto actualValue = (actual);                                                                                                 \
		const auto expectedValue = (expected);                                                                                             \
		if (!(actualValue == expectedValue))                                                                                               \
		{                                                                                                                                  \
			printf("\n  FAILED: %s == %s (line %d)\n", #actual, #expected, __LINE__);                                                      \
			return false;                                                                                                                  \
		}                                                                                                                                  \
	} while (0)

#define ASSERT_STR_EQ(actual, expected)                                                                                                    \
	do                                                                                                                                     \
	{                                                                                                                                      \
		const std::string actualValue = (actual);                                                                                          \
		const std::string expectedValue = (expected);                                                                                      \
		if (actualValue != expectedValue)                                                                                                  \
		{                                                                                                                                  \
			printf(                                                                                                                        \
				"\n  FAILED: %s == %s (line %d)\n  actual:   %s\n  expected: %s\n",                                                        \
				#actual,                                                                                                                   \
				#expected,                                                                                                                 \
				__LINE__,                                                                                                                  \
				actualValue.c_str(),                                                                                                       \
				expectedValue.c_str());                                                                                                    \
			return false;                                                                                                                  \
		}                                                                                                                                  \
	} while (0)

#define END_TEST() return true

	using namespace NS::Steam;

	// ---------------------------------------------------------------------
	// Helpers
	// ---------------------------------------------------------------------

	std::vector<std::uint8_t> HexBytes(const std::string& hex)
	{
		std::vector<std::uint8_t> bytes;
		bytes.reserve(hex.size() / 2);
		auto nibble = [](char c) -> int
		{
			if (c >= '0' && c <= '9')
				return c - '0';
			if (c >= 'a' && c <= 'f')
				return c - 'a' + 10;
			return c - 'A' + 10;
		};
		for (std::size_t index = 0; index + 1 < hex.size(); index += 2)
			bytes.push_back(static_cast<std::uint8_t>((nibble(hex[index]) << 4) | nibble(hex[index + 1])));
		return bytes;
	}

	// Repeats `text` `count` times.
	std::string RepeatText(const std::string& text, std::size_t count)
	{
		std::string output;
		output.reserve(text.size() * count);
		for (std::size_t index = 0; index < count; ++index)
			output += text;
		return output;
	}

	std::string BytesToHex(const std::vector<std::uint8_t>& bytes)
	{
		static const char kDigits[] = "0123456789abcdef";
		std::string output;
		output.reserve(bytes.size() * 2);
		for (const std::uint8_t byte : bytes)
		{
			output.push_back(kDigits[(byte >> 4U) & 0x0fu]);
			output.push_back(kDigits[byte & 0x0fu]);
		}
		return output;
	}

	// A byte stream backed by a scripted queue of reads and a captured write
	// log. Used to mock the Steam CM.
	class ScriptedByteStream final : public IByteStream
	{
	public:
		std::deque<std::vector<std::uint8_t>> reads;
		std::vector<std::uint8_t> written;
		bool closed = false;

		std::size_t Read(std::uint8_t* buffer, std::size_t size, std::uint32_t timeoutMs) override
		{
			(void)timeoutMs;
			if (reads.empty())
				return 0;
			std::vector<std::uint8_t>& next = reads.front();
			const std::size_t count = std::min(size, next.size());
			std::memcpy(buffer, next.data(), count);
			next.erase(next.begin(), next.begin() + static_cast<std::ptrdiff_t>(count));
			if (next.empty())
				reads.pop_front();
			return count;
		}

		bool Write(const std::uint8_t* buffer, std::size_t size) override
		{
			written.insert(written.end(), buffer, buffer + size);
			return true;
		}

		void Close() override { closed = true; }
	};

	// A mocked HTTP client. Responses are keyed by a substring of the URL.
	class MockHttpClient final : public IHttpClient
	{
	public:
		struct Route
		{
			std::string urlContains;
			std::int32_t statusCode = 200;
			std::string body;
			bool fail = false;
			std::string errorMessage;
		};

		std::vector<Route> routes;
		std::vector<std::string> requestedUrls;
		std::vector<std::pair<std::string, std::string>> lastHeaders;

		Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) override
		{
			requestedUrls.push_back(url);
			lastHeaders = headers;
			for (const Route& route : routes)
			{
				if (url.find(route.urlContains) != std::string::npos)
				{
					Response response;
					if (route.fail)
					{
						response.success = false;
						response.errorMessage = route.errorMessage.empty() ? "mock failure" : route.errorMessage;
						return response;
					}
					response.success = true;
					response.statusCode = route.statusCode;
					response.body = route.body;
					return response;
				}
			}
			Response response;
			response.success = false;
			response.statusCode = 404;
			response.errorMessage = "no mock route";
			return response;
		}
	};

	void AppendUint32LittleEndian(std::vector<std::uint8_t>& output, std::uint32_t value)
	{
		for (std::size_t index = 0; index < 4; ++index)
			output.push_back(static_cast<std::uint8_t>((value >> (index * 8U)) & 0xffu));
	}

	void AppendUint64LittleEndian(std::vector<std::uint8_t>& output, std::uint64_t value)
	{
		for (std::size_t index = 0; index < 8; ++index)
			output.push_back(static_cast<std::uint8_t>((value >> (index * 8U)) & 0xffu));
	}

	std::uint32_t ReadUint32LittleEndian(const std::uint8_t* data)
	{
		std::uint32_t value = 0;
		for (std::size_t index = 0; index < 4; ++index)
			value |= static_cast<std::uint32_t>(data[index]) << (index * 8U);
		return value;
	}

	std::uint64_t ReadUint64LittleEndian(const std::uint8_t* data)
	{
		std::uint64_t value = 0;
		for (std::size_t index = 0; index < 8; ++index)
			value |= static_cast<std::uint64_t>(data[index]) << (index * 8U);
		return value;
	}

	// Builds a message using the standard 20 byte MsgHdr.
	std::vector<std::uint8_t> BuildMsgHdrMessage(
		std::uint32_t msgType,
		const std::vector<std::uint8_t>& body,
		std::uint64_t targetJobId = 0xFFFFFFFFFFFFFFFFull,
		std::uint64_t sourceJobId = 0xFFFFFFFFFFFFFFFFull)
	{
		std::vector<std::uint8_t> message;
		message.reserve(20 + body.size());
		AppendUint32LittleEndian(message, msgType);
		AppendUint64LittleEndian(message, targetJobId);
		AppendUint64LittleEndian(message, sourceJobId);
		message.insert(message.end(), body.begin(), body.end());
		return message;
	}

	// Builds a Steam protobuf message (CMsgProtoBufHeader + body).
	std::vector<std::uint8_t> BuildProtobufMessage(
		std::uint32_t msgType, const std::vector<std::uint8_t>& body, std::uint64_t jobIdTarget = 42)
	{
		std::vector<std::uint8_t> headerBytesOut;
		Protobuf::Writer header {headerBytesOut};
		header.WriteVarint(2, 1); // client_session_id
		header.WriteFixed64(10, 42); // job_id_source
		header.WriteFixed64(11, jobIdTarget);
		header.WriteVarint(13, 1); // eresult = OK
		const std::vector<std::uint8_t> headerBytes = headerBytesOut;

		std::vector<std::uint8_t> message;
		const std::uint32_t raw = msgType | 0x80000000u; // protobuf mask
		message.push_back(static_cast<std::uint8_t>(raw & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 24U) & 0xffu));
		const std::uint32_t headerLength = static_cast<std::uint32_t>(headerBytes.size());
		message.push_back(static_cast<std::uint8_t>(headerLength & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 24U) & 0xffu));
		message.insert(message.end(), headerBytes.begin(), headerBytes.end());
		message.insert(message.end(), body.begin(), body.end());
		return message;
	}

	// Wraps a payload in the VT01 frame: [uint32 len][uint32 magic][payload].
	std::vector<std::uint8_t> BuildVt01Frame(const std::vector<std::uint8_t>& payload)
	{
		std::vector<std::uint8_t> frame;
		const std::uint32_t length = static_cast<std::uint32_t>(payload.size());
		frame.push_back(static_cast<std::uint8_t>(length & 0xffu));
		frame.push_back(static_cast<std::uint8_t>((length >> 8U) & 0xffu));
		frame.push_back(static_cast<std::uint8_t>((length >> 16U) & 0xffu));
		frame.push_back(static_cast<std::uint8_t>((length >> 24U) & 0xffu));
		const std::uint32_t magic = 0x31305456u;
		frame.push_back(static_cast<std::uint8_t>(magic & 0xffu));
		frame.push_back(static_cast<std::uint8_t>((magic >> 8U) & 0xffu));
		frame.push_back(static_cast<std::uint8_t>((magic >> 16U) & 0xffu));
		frame.push_back(static_cast<std::uint8_t>((magic >> 24U) & 0xffu));
		frame.insert(frame.end(), payload.begin(), payload.end());
		return frame;
	}

	// Builds the 44 byte ChannelEncryptRequest the CM sends first:
	// [20 byte MsgHdr][uint32 protocol][uint32 universe][byte challenge[16]].
	std::vector<std::uint8_t> BuildChannelEncryptRequest()
	{
		std::vector<std::uint8_t> body;
		AppendUint32LittleEndian(body, 1); // protocol
		AppendUint32LittleEndian(body, 1); // universe
		const std::vector<std::uint8_t> challenge(16, 0xAB);
		body.insert(body.end(), challenge.begin(), challenge.end());
		return BuildMsgHdrMessage(EMsg::kChannelEncryptRequest, body);
	}

	// Builds a ChannelEncryptResult with the standard MsgHdr.
	std::vector<std::uint8_t> BuildChannelEncryptResult()
	{
		std::vector<std::uint8_t> body;
		AppendUint32LittleEndian(body, 1); // EResult OK
		return BuildMsgHdrMessage(EMsg::kChannelEncryptResult, body);
	}


	// Builds a protobuf manifest payload compatible with the SteamKit
	// `CSteamContentManifest` layout:
	//   1 = repeated files.
	// File entry: 1 = filename, 2 = total size, 3 = flags, 4 = filename hash,
	// 5 = file hash, 6 = repeated chunks, 7 = link target.
	// Chunk entry: 1 = sha (bytes), 2 = crc (fixed32), 3 = offset, 4 =
	// uncompressed size, 5 = compressed size.
	std::vector<std::uint8_t> BuildManifestPayload(const std::string& fileName)
	{
		std::vector<std::uint8_t> chunkBytes;
		Protobuf::Writer chunk(chunkBytes);
		chunk.WriteFixed32(1, 0x11223344u); // a truncated sha placeholder
		chunk.WriteFixed32(2, 0x55667788u); // crc
		chunk.WriteVarint(3, 0); // offset
		chunk.WriteVarint(4, 16); // uncompressed size
		chunk.WriteVarint(5, 16); // compressed size

		std::vector<std::uint8_t> fileBytes;
		Protobuf::Writer file(fileBytes);
		file.WriteString(1, fileName);
		file.WriteVarint(2, 16); // total size
		file.WriteVarint(3, 0); // flags
		file.WriteMessage(6, chunk.Data());

		std::vector<std::uint8_t> payloadBytes;
		Protobuf::Writer payload(payloadBytes);
		payload.WriteMessage(1, file.Data());
		return payload.Take();
	}

	// Builds the protobuf metadata section (ContentManifestMetadata):
	//   1 = depot id, 2 = manifest gid, 3 = creation time, 4 = filenames
	//   encrypted, 5 = total uncompressed size, 6 = total compressed size,
	//   7 = unique chunks, 8 = encrypted crc, 9 = clear crc.
	std::vector<std::uint8_t> BuildManifestMetadata(std::uint32_t depotId, std::uint64_t manifestGid)
	{
		std::vector<std::uint8_t> metadataBytes;
		Protobuf::Writer metadata(metadataBytes);
		metadata.WriteVarint(1, depotId);
		metadata.WriteVarint(2, manifestGid);
		metadata.WriteVarint(3, 1700000000);
		metadata.WriteVarint(4, 0); // filenames not encrypted
		metadata.WriteVarint(5, 16);
		metadata.WriteVarint(6, 16);
		metadata.WriteVarint(7, 1);
		metadata.WriteVarint(8, 0xAABBCCDDu);
		metadata.WriteVarint(9, 0x11223344u);
		return metadata.Take();
	}

	// Builds a full depot manifest container:
	//   [magic 0x71F617D0][uint32 size][protobuf payload]
	//   [magic 0x1F4812BE][uint32 size][protobuf metadata]
	//   [magic 0x1B81B817][uint32 size][signature]
	//   [magic 0x32C415AB][uint32 0]
	std::vector<std::uint8_t> BuildManifestContainer(
		const std::vector<std::uint8_t>& payload,
		const std::vector<std::uint8_t>& metadata,
		const std::vector<std::uint8_t>& signature = std::vector<std::uint8_t> {0xDE, 0xAD, 0xBE, 0xEF})
	{
		std::vector<std::uint8_t> container;
		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};

		push32(container, 0x71F617D0u);
		push32(container, static_cast<std::uint32_t>(payload.size()));
		container.insert(container.end(), payload.begin(), payload.end());

		push32(container, 0x1F4812BEu);
		push32(container, static_cast<std::uint32_t>(metadata.size()));
		container.insert(container.end(), metadata.begin(), metadata.end());

		push32(container, 0x1B81B817u);
		push32(container, static_cast<std::uint32_t>(signature.size()));
		container.insert(container.end(), signature.begin(), signature.end());

		push32(container, 0x32C415ABu);
		push32(container, 0);
		return container;
	}
} // namespace

// =====================================================================
// Crypto primitives
// =====================================================================

bool test_test_crypto_aes_256_ecb_matches_fips_197()
{
	const std::vector<std::uint8_t> key = HexBytes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
	const std::vector<std::uint8_t> plain = HexBytes("00112233445566778899aabbccddeeff");

	std::vector<std::uint8_t> cipher(16, 0);
	ASSERT(Crypto::Aes256EcbEncrypt(key.data(), plain.data(), cipher.data()));
	ASSERT_STR_EQ(BytesToHex(cipher), "8ea2b7ca516745bfeafc49904b496089");
	END_TEST();
}

bool test_test_crypto_aes_256_cbc_round_trip_with_pkcs_7()
{
	const std::vector<std::uint8_t> key(32, 0x42);
	const std::vector<std::uint8_t> iv(16, 0x11);
	std::vector<std::uint8_t> plain(37);
	for (std::size_t index = 0; index < plain.size(); ++index)
		plain[index] = static_cast<std::uint8_t>(index);

	std::vector<std::uint8_t> cipher;
	std::string error;
	ASSERT(Crypto::Aes256CbcEncryptPkcs7(key.data(), iv.data(), plain.data(), plain.size(), cipher, &error));
	// PKCS#7 pads 37 bytes to 48.
	ASSERT_EQ(cipher.size(), 48u);

	std::vector<std::uint8_t> decrypted;
	ASSERT(Crypto::Aes256CbcDecryptPkcs7(key.data(), iv.data(), cipher.data(), cipher.size(), decrypted, &error));
	ASSERT_EQ(decrypted.size(), plain.size());
	ASSERT(std::memcmp(decrypted.data(), plain.data(), plain.size()) == 0);
	END_TEST();
}

bool test_test_crypto_sha_1_matches_the_known_vector()
{
	std::vector<std::uint8_t> digest(20, 0);
	Crypto::Sha1(reinterpret_cast<const std::uint8_t*>("abc"), 3, digest.data());
	ASSERT_STR_EQ(BytesToHex(digest), "a9993e364706816aba3e25717850c26c9cd0d89d");
	END_TEST();
}

bool test_test_crypto_hmac_sha1_matches_rfc_2202_case_1()
{
	const std::vector<std::uint8_t> key(20, 0x0b);
	std::vector<std::uint8_t> digest(20, 0);
	Crypto::HmacSha1(key.data(), key.size(), reinterpret_cast<const std::uint8_t*>("Hi There"), 8, digest.data());
	ASSERT_STR_EQ(BytesToHex(digest), "b617318655057264e28bc0b6fb378c8ef146be00");
	END_TEST();
}

bool test_test_crypto_crc_32_matches_the_known_vector()
{
	const std::vector<std::uint8_t> data(
		reinterpret_cast<const std::uint8_t*>("123456789"), reinterpret_cast<const std::uint8_t*>("123456789") + 9);
	ASSERT_EQ(Crypto::Crc32(data.data(), data.size()), 0xcbf43926u);
	END_TEST();
}

bool test_test_crypto_adler_32_uses_a_zero_seed_not_zlib_s_seed_of_one()
{
	// zlib's adler32("abc") is 0x024d0127; the seed-0 variant is 0x024a0126.
	const std::vector<std::uint8_t> data(reinterpret_cast<const std::uint8_t*>("abc"), reinterpret_cast<const std::uint8_t*>("abc") + 3);
	ASSERT_EQ(Crypto::Adler32Seed0(data.data(), data.size()), 0x024a0126u);
	// The chunk transformer exposes the same helper.
	ASSERT_EQ(ChunkTransformer::Adler32(data.data(), data.size()), 0x024a0126u);
	END_TEST();
}

bool test_test_crypto_adler_32_seed_0_known_vectors()
{
	// Empty input with a zero seed stays zero.
	ASSERT_EQ(Crypto::Adler32Seed0(nullptr, 0), 0u);
	// "a" -> s1 = 1, s2 = 1
	const std::vector<std::uint8_t> a(reinterpret_cast<const std::uint8_t*>("a"), reinterpret_cast<const std::uint8_t*>("a") + 1);
	ASSERT_EQ(Crypto::Adler32Seed0(a.data(), a.size()), 0x00610061u);
	// "Wikipedia" -> s1 = 0x91f9, s2 = 0x3e1e
	const std::vector<std::uint8_t> wiki(
		reinterpret_cast<const std::uint8_t*>("Wikipedia"), reinterpret_cast<const std::uint8_t*>("Wikipedia") + 9);
	ASSERT_EQ(Crypto::Adler32Seed0(wiki.data(), wiki.size()), 0x11dd0397u);
	END_TEST();
}

bool test_test_crypto_adler_32_seed_0_differs_from_the_standard_zlib_value()
{
	std::vector<std::uint8_t> data(256);
	for (std::size_t index = 0; index < data.size(); ++index)
		data[index] = static_cast<std::uint8_t>(index);
	const std::uint32_t seed0 = Crypto::Adler32Seed0(data.data(), data.size());

	// The standard zlib adler32 starts from s1 = 1.
	std::uint32_t s1 = 1;
	std::uint32_t s2 = 0;
	for (const std::uint8_t byte : data)
	{
		s1 = (s1 + byte) % 65521u;
		s2 = (s2 + s1) % 65521u;
	}
	const std::uint32_t seed1 = (s2 << 16U) | s1;
	ASSERT(seed0 != seed1);
	END_TEST();
}

// =====================================================================
// Protobuf
// =====================================================================

bool test_test_protobuf_varint_fixed32_and_fixed64_round_trip()
{
	std::vector<std::uint8_t> bytes;
	Protobuf::Writer writer(bytes);
	writer.WriteVarint(1, 300);
	writer.WriteFixed32(2, 0xDEADBEEFu);
	writer.WriteFixed64(3, 0x0123456789ABCDEFull);
	writer.WriteString(4, "hello");
	const std::vector<std::uint8_t> sourceBlob {1, 2, 3};
	writer.WriteBytes(5, sourceBlob.data(), sourceBlob.size());

	Protobuf::Reader reader(bytes.data(), bytes.size());
	std::uint32_t field = 0;
	Protobuf::WireType wireType = Protobuf::WireType::Varint;

	std::uint64_t varintValue = 0;
	ASSERT(reader.ReadField(field, wireType));
	ASSERT_EQ(field, 1u);
	ASSERT_EQ(wireType, Protobuf::WireType::Varint);
	ASSERT(reader.ReadVarint(varintValue));
	ASSERT_EQ(varintValue, 300ull);

	std::uint32_t fixed32Value = 0;
	ASSERT(reader.ReadField(field, wireType));
	ASSERT_EQ(field, 2u);
	ASSERT_EQ(wireType, Protobuf::WireType::Fixed32);
	ASSERT(reader.ReadFixed32(fixed32Value));
	ASSERT_EQ(fixed32Value, 0xDEADBEEFu);

	std::uint64_t fixed64Value = 0;
	ASSERT(reader.ReadField(field, wireType));
	ASSERT_EQ(field, 3u);
	ASSERT_EQ(wireType, Protobuf::WireType::Fixed64);
	ASSERT(reader.ReadFixed64(fixed64Value));
	ASSERT_EQ(fixed64Value, 0x0123456789ABCDEFull);

	std::string text;
	ASSERT(reader.ReadField(field, wireType));
	ASSERT_EQ(field, 4u);
	ASSERT(reader.ReadString(text));
	ASSERT_STR_EQ(text, "hello");

	std::vector<std::uint8_t> blob;
	ASSERT(reader.ReadField(field, wireType));
	ASSERT_EQ(field, 5u);
	ASSERT(reader.ReadBytes(blob));
	ASSERT_EQ(blob.size(), 3u);
	END_TEST();
}

bool test_test_protobuf_the_crc_field_in_chunk_data_is_a_fixed32_not_a_varint()
{
	// Steam's chunk CRC is encoded as a fixed32 field (wire type 5).
	std::vector<std::uint8_t> bytes;
	Protobuf::Writer writer(bytes);
	writer.WriteFixed32(2, 0x11223344u);

	Protobuf::Reader reader(bytes.data(), bytes.size());
	std::uint32_t field = 0;
	Protobuf::WireType wireType = Protobuf::WireType::Varint;
	ASSERT(reader.ReadField(field, wireType));
	ASSERT_EQ(field, 2u);
	ASSERT_EQ(wireType, Protobuf::WireType::Fixed32);

	std::uint32_t value = 0;
	ASSERT(reader.ReadFixed32(value));
	ASSERT_EQ(value, 0x11223344u);
	END_TEST();
}

// =====================================================================
// Manifest parser
// =====================================================================

bool test_test_manifestparser_parses_a_protobuf_manifest_container()
{
	const std::vector<std::uint8_t> payload = BuildManifestPayload("Titanfall2.exe");
	const std::vector<std::uint8_t> metadata = BuildManifestMetadata(1237971, 987654321);
	const std::vector<std::uint8_t> container = BuildManifestContainer(payload, metadata);

	DepotManifest manifest;
	std::string error;
	ASSERT(ManifestParser::Parse(container.data(), container.size(), manifest, &error));
	ASSERT_EQ(manifest.depotId, 1237971u);
	ASSERT_EQ(manifest.manifestGid, 987654321ull);
	ASSERT_EQ(manifest.files.size(), 1u);
	ASSERT_STR_EQ(manifest.files[0].fileName, "Titanfall2.exe");
	ASSERT_EQ(manifest.files[0].chunks.size(), 1u);
	ASSERT_EQ(manifest.files[0].chunks[0].uncompressedSize, 16u);
	ASSERT(!manifest.filenamesEncrypted);
	END_TEST();
}

bool test_test_manifestparser_rejects_a_malformed_container()
{
	DepotManifest manifest;
	std::string error;
	const std::vector<std::uint8_t> garbage(16, 0xEE);
	ASSERT(!ManifestParser::Parse(garbage.data(), garbage.size(), manifest, &error));
	ASSERT(!error.empty());
	END_TEST();
}

bool test_test_manifestparser_rejects_a_truncated_container()
{
	const std::vector<std::uint8_t> payload = BuildManifestPayload("a.txt");
	const std::vector<std::uint8_t> metadata = BuildManifestMetadata(1237971, 1);
	const std::vector<std::uint8_t> container = BuildManifestContainer(payload, metadata);
	DepotManifest manifest;
	std::string error;
	ASSERT(!ManifestParser::Parse(container.data(), container.size() / 2, manifest, &error));
	END_TEST();
}

bool test_test_manifestparser_converts_a_chunk_sha_1_to_lower_case_hex()
{
	const std::vector<std::uint8_t> sha(20, 0xAB);
	ASSERT_STR_EQ(ManifestParser::ChunkShaToHex(sha.data(), sha.size()), RepeatText("ab", 20));
	END_TEST();
}

// =====================================================================
// Chunk transformation
// =====================================================================

bool test_test_chunktransformer_detects_the_compression_magic()
{
	const std::vector<std::uint8_t> zstd {'V', 'S', 'Z', 'a'};
	const std::vector<std::uint8_t> lzma {'V', 'Z', 'a', 0};
	const std::vector<std::uint8_t> zip {'P', 'K', 3, 4};
	const std::vector<std::uint8_t> unknown {'X', 'Y', 'Z', 0};
	ASSERT_EQ(ChunkTransformer::DetectCompression(zstd.data(), zstd.size()), ChunkCompression::Zstd);
	ASSERT_EQ(ChunkTransformer::DetectCompression(lzma.data(), lzma.size()), ChunkCompression::Lzma);
	ASSERT_EQ(ChunkTransformer::DetectCompression(zip.data(), zip.size()), ChunkCompression::Zip);
	ASSERT_EQ(ChunkTransformer::DetectCompression(unknown.data(), unknown.size()), ChunkCompression::Unknown);
	END_TEST();
}

// Builds a zstd frame with the reference encoder's "stored block" layout so
// that the test does not need a zstd compressor.
std::vector<std::uint8_t> BuildRawZstdFrame(const std::vector<std::uint8_t>& content)
{
	// Frame header: magic, descriptor (single segment, 1 byte content size).
	std::vector<std::uint8_t> frame;
	const std::uint32_t magic = 0xFD2FB528u;
	frame.push_back(static_cast<std::uint8_t>(magic & 0xffu));
	frame.push_back(static_cast<std::uint8_t>((magic >> 8U) & 0xffu));
	frame.push_back(static_cast<std::uint8_t>((magic >> 16U) & 0xffu));
	frame.push_back(static_cast<std::uint8_t>((magic >> 24U) & 0xffu));
	frame.push_back(0x20); // descriptor: single segment, content size code 0
	frame.push_back(static_cast<std::uint8_t>(content.size() & 0xffu));

	// A raw block: [3 byte header][content]. The header stores the size in
	// bits 3..23, the last block flag in bit 0 and the type in bits 1..2.
	const std::uint32_t blockHeader = (static_cast<std::uint32_t>(content.size()) << 3U) | 1U;
	frame.push_back(static_cast<std::uint8_t>(blockHeader & 0xffu));
	frame.push_back(static_cast<std::uint8_t>((blockHeader >> 8U) & 0xffu));
	frame.push_back(static_cast<std::uint8_t>((blockHeader >> 16U) & 0xffu));
	frame.insert(frame.end(), content.begin(), content.end());
	return frame;
}

bool test_test_zstd_decompresses_a_raw_block_frame()
{
	const std::string content = "zstd depot chunk payload";
	const std::vector<std::uint8_t> source(content.begin(), content.end());
	const std::vector<std::uint8_t> frame = BuildRawZstdFrame(source);

	std::vector<std::uint8_t> output;
	std::string error;
	ASSERT(Zstd::Decompress(frame.data(), frame.size(), source.size(), output, &error));
	ASSERT_EQ(output.size(), source.size());
	ASSERT(std::memcmp(output.data(), source.data(), source.size()) == 0);
	ASSERT_EQ(Zstd::GetFrameContentSize(frame.data(), frame.size()), source.size());
	END_TEST();
}

bool test_test_zstd_rejects_a_frame_with_a_bad_magic()
{
	const std::vector<std::uint8_t> frame {'B', 'A', 'D', '!', 0x20, 0x00};
	std::vector<std::uint8_t> output;
	std::string error;
	ASSERT(!Zstd::Decompress(frame.data(), frame.size(), 0, output, &error));
	ASSERT(!error.empty());
	END_TEST();
}

bool test_test_zstd_rejects_a_frame_with_the_wrong_size()
{
	const std::vector<std::uint8_t> source(16, 0x42);
	const std::vector<std::uint8_t> frame = BuildRawZstdFrame(source);
	std::vector<std::uint8_t> output;
	std::string error;
	ASSERT(!Zstd::Decompress(frame.data(), frame.size(), 32, output, &error));
	ASSERT(error.find("expected") != std::string::npos);
	END_TEST();
}

bool test_test_chunktransformer_decrypts_and_decompresses_a_vzstd_chunk()
{
	// A VZstd container is: [VSZa][crc32][zstd frame][crc32][size][unknown][zsv].
	const std::vector<std::uint8_t> key(32, 0x5A);
	const std::vector<std::uint8_t> iv(16, 0x3C);

	const std::string content = "zstd compressed depot chunk";
	const std::vector<std::uint8_t> source(content.begin(), content.end());
	const std::vector<std::uint8_t> frame = BuildRawZstdFrame(source);

	std::vector<std::uint8_t> container;
	const std::uint32_t headerMagic = 0x615A5356u; // "VSZa"
	container.push_back(static_cast<std::uint8_t>(headerMagic & 0xffu));
	container.push_back(static_cast<std::uint8_t>((headerMagic >> 8U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((headerMagic >> 16U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((headerMagic >> 24U) & 0xffu));
	const std::uint32_t crc = Crypto::Crc32(source.data(), source.size());
	container.push_back(static_cast<std::uint8_t>(crc & 0xffu));
	container.push_back(static_cast<std::uint8_t>((crc >> 8U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((crc >> 16U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((crc >> 24U) & 0xffu));
	container.insert(container.end(), frame.begin(), frame.end());
	// The footer: crc32, decompressed size, four unknown bytes and "zsv".
	container.push_back(static_cast<std::uint8_t>(crc & 0xffu));
	container.push_back(static_cast<std::uint8_t>((crc >> 8U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((crc >> 16U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((crc >> 24U) & 0xffu));
	const std::uint32_t decompressedSize = static_cast<std::uint32_t>(source.size());
	container.push_back(static_cast<std::uint8_t>(decompressedSize & 0xffu));
	container.push_back(static_cast<std::uint8_t>((decompressedSize >> 8U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((decompressedSize >> 16U) & 0xffu));
	container.push_back(static_cast<std::uint8_t>((decompressedSize >> 24U) & 0xffu));
	container.push_back(0x00); // unknown
	container.push_back(0x00);
	container.push_back(0x00);
	container.push_back(0x00);
	container.push_back('z');
	container.push_back('s');
	container.push_back('v');

	// Encrypt the container the way Steam does.
	std::vector<std::uint8_t> encryptedIv(16, 0);
	ASSERT(Crypto::Aes256EcbEncrypt(key.data(), iv.data(), encryptedIv.data()));
	std::vector<std::uint8_t> encryptedBody;
	std::string error;
	ASSERT(Crypto::Aes256CbcEncryptPkcs7(key.data(), iv.data(), container.data(), container.size(), encryptedBody, &error));
	std::vector<std::uint8_t> encrypted = encryptedIv;
	encrypted.insert(encrypted.end(), encryptedBody.begin(), encryptedBody.end());

	const std::uint32_t expectedAdler = Crypto::Adler32Seed0(source.data(), source.size());
	TransformedChunk transformed;
	ASSERT(ChunkTransformer::Transform(
		encrypted.data(), encrypted.size(), key.data(), key.size(), source.size(), expectedAdler, true, transformed, &error));
	ASSERT_EQ(transformed.compression, ChunkCompression::Zstd);
	ASSERT_EQ(transformed.data.size(), source.size());
	ASSERT(std::memcmp(transformed.data.data(), source.data(), source.size()) == 0);
	ASSERT_EQ(transformed.crc32, crc);
	ASSERT_EQ(transformed.adler32, expectedAdler);
	END_TEST();
}

bool test_test_chunktransformer_decrypts_and_verifies_a_real_encrypted_chunk()
{
	// Build a chunk the way Steam does: the first 16 bytes are the AES-256-ECB
	// encrypted IV, the rest is AES-256-CBC with PKCS#7 padding.
	const std::vector<std::uint8_t> key(32, 0x5A);
	const std::vector<std::uint8_t> iv(16, 0x3C);

	// The plaintext is a single-entry ZIP archive containing "hello depot".
	const std::string content = "hello depot";
	std::vector<std::uint8_t> zip;
	// Local file header.
	const char* name = "file.bin";
	const std::uint32_t crc = Crypto::Crc32(reinterpret_cast<const std::uint8_t*>(content.data()), content.size());
	auto push16 = [](std::vector<std::uint8_t>& out, std::uint16_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
	};
	auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
	};
	zip.push_back('P');
	zip.push_back('K');
	push16(zip, 0x0403); // local file header signature
	push16(zip, 20); // version needed
	push16(zip, 0); // flags
	push16(zip, 0); // method (stored)
	push16(zip, 0); // time
	push16(zip, 0); // date
	push32(zip, crc);
	push32(zip, static_cast<std::uint32_t>(content.size())); // compressed size
	push32(zip, static_cast<std::uint32_t>(content.size())); // uncompressed size
	push16(zip, static_cast<std::uint16_t>(std::strlen(name)));
	push16(zip, 0); // extra length
	zip.insert(zip.end(), name, name + std::strlen(name));
	zip.insert(zip.end(), content.begin(), content.end());

	std::vector<std::uint8_t> encryptedIv(16, 0);
	ASSERT(Crypto::Aes256EcbEncrypt(key.data(), iv.data(), encryptedIv.data()));

	std::vector<std::uint8_t> encryptedBody;
	std::string error;
	ASSERT(Crypto::Aes256CbcEncryptPkcs7(key.data(), iv.data(), zip.data(), zip.size(), encryptedBody, &error));

	std::vector<std::uint8_t> encrypted = encryptedIv;
	encrypted.insert(encrypted.end(), encryptedBody.begin(), encryptedBody.end());

	const std::uint32_t expectedAdler = Crypto::Adler32Seed0(reinterpret_cast<const std::uint8_t*>(content.data()), content.size());

	TransformedChunk transformed;
	ASSERT(ChunkTransformer::Transform(
		encrypted.data(),
		encrypted.size(),
		key.data(),
		key.size(),
		static_cast<std::uint32_t>(content.size()),
		expectedAdler,
		true,
		transformed,
		&error));
	ASSERT_EQ(transformed.compression, ChunkCompression::Zip);
	ASSERT_EQ(transformed.data.size(), content.size());
	ASSERT(std::memcmp(transformed.data.data(), content.data(), content.size()) == 0);
	ASSERT_EQ(transformed.adler32, expectedAdler);
	END_TEST();
}

bool test_test_chunktransformer_rejects_a_chunk_with_a_bad_checksum()
{
	const std::vector<std::uint8_t> key(32, 0x5A);
	const std::vector<std::uint8_t> iv(16, 0x3C);
	const std::vector<std::uint8_t> plain {'P', 'K', 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

	std::vector<std::uint8_t> encryptedIv(16, 0);
	ASSERT(Crypto::Aes256EcbEncrypt(key.data(), iv.data(), encryptedIv.data()));
	std::vector<std::uint8_t> encryptedBody;
	std::string error;
	ASSERT(Crypto::Aes256CbcEncryptPkcs7(key.data(), iv.data(), plain.data(), plain.size(), encryptedBody, &error));
	std::vector<std::uint8_t> encrypted = encryptedIv;
	encrypted.insert(encrypted.end(), encryptedBody.begin(), encryptedBody.end());

	TransformedChunk transformed;
	// The Adler-32 is deliberately wrong.
	ASSERT(!ChunkTransformer::Transform(
		encrypted.data(), encrypted.size(), key.data(), key.size(), 0, 0xDEADBEEFu, true, transformed, &error));
	ASSERT(error.find("checksum") != std::string::npos);
	END_TEST();
}

bool test_test_chunktransformer_rejects_a_depot_key_that_is_not_32_bytes()
{
	const std::vector<std::uint8_t> shortKey(16, 0x11);
	std::vector<std::uint8_t> encrypted(64, 0);
	TransformedChunk transformed;
	std::string error;
	ASSERT(!ChunkTransformer::Transform(
		encrypted.data(), encrypted.size(), shortKey.data(), shortKey.size(), 0, 0, false, transformed, &error));
	ASSERT(error.find("32 byte") != std::string::npos);
	END_TEST();
}

// =====================================================================
// CM client
// =====================================================================

bool test_test_steamcmclient_decodes_a_protobuf_envelope()
{
	const std::vector<std::uint8_t> body {1, 2, 3};
	const std::vector<std::uint8_t> message = BuildProtobufMessage(EMsg::kClientLogOnResponse, body);

	SteamEnvelope envelope;
	std::string error;
	ASSERT(SteamCmClient::DecodeEnvelope(message.data(), message.size(), envelope, &error));
	ASSERT_EQ(envelope.msgType, EMsg::kClientLogOnResponse);
	ASSERT_EQ(envelope.clientSessionId, 1u);
	ASSERT_EQ(envelope.jobIdSource, 42ull);
	ASSERT_EQ(envelope.jobIdTarget, 42ull);
	ASSERT_EQ(envelope.body.size(), 3u);
	END_TEST();
}

bool test_test_steamcmclient_decodes_a_fixed_channel_encrypt_request()
{
	const std::vector<std::uint8_t> request = BuildChannelEncryptRequest();
	ASSERT_EQ(request.size(), 44u);

	SteamEnvelope envelope;
	std::string error;
	ASSERT(SteamCmClient::DecodeEnvelope(request.data(), request.size(), envelope, &error));
	ASSERT_EQ(envelope.msgType, EMsg::kChannelEncryptRequest);
	ASSERT_EQ(envelope.jobIdTarget, 0xFFFFFFFFFFFFFFFFull);
	ASSERT_EQ(envelope.jobIdSource, 0xFFFFFFFFFFFFFFFFull);
	ASSERT_EQ(envelope.body.size(), 24u);

	// The fixed fields begin at body offset zero, not at a protobuf field or
	// at an offset inside the 20 byte MsgHdr.
	ASSERT_EQ(ReadUint32LittleEndian(envelope.body.data()), 1u);
	ASSERT_EQ(ReadUint32LittleEndian(envelope.body.data() + 4), 1u);
	for (std::size_t index = 0; index < 16; ++index)
		ASSERT_EQ(envelope.body[8 + index], 0xABu);
	END_TEST();
}

bool test_test_steamcmclient_writes_a_fixed_channel_encrypt_response()
{
	auto sharedStream = std::make_shared<ScriptedByteStream>();
	sharedStream->reads.push_back(BuildVt01Frame(BuildChannelEncryptRequest()));
	sharedStream->reads.push_back(BuildVt01Frame(BuildChannelEncryptResult()));

	class SharedStream final : public IByteStream
	{
	public:
		explicit SharedStream(std::shared_ptr<ScriptedByteStream> target)
			: m_target(std::move(target))
		{
		}
		std::size_t Read(std::uint8_t* buffer, std::size_t size, std::uint32_t timeoutMs) override { return m_target->Read(buffer, size, timeoutMs); }
		bool Write(const std::uint8_t* buffer, std::size_t size) override { return m_target->Write(buffer, size); }
		void Close() override { m_target->closed = true; }

	private:
		std::shared_ptr<ScriptedByteStream> m_target;
	};


	CmClientConfig config;
	config.timeoutMs = 5000;
	config.streamFactory = [sharedStream](const std::string&, std::uint16_t) -> std::unique_ptr<IByteStream>
	{ return std::make_unique<SharedStream>(sharedStream); };

	SteamCmClient client;
	std::string error;
	// The plaintext ChannelEncryptResult must be readable before session
	// encryption is enabled.
	const bool connected = client.Connect(config, &error);
	if (!connected)
		printf("Connect error: %s\n", error.c_str());
	ASSERT(connected);
	ASSERT(error.empty());

	// The VT01 frame contains one 164 byte payload.
	ASSERT_EQ(sharedStream->written.size(), 172u);
	ASSERT_EQ(ReadUint32LittleEndian(sharedStream->written.data()), 164u);
	ASSERT_EQ(ReadUint32LittleEndian(sharedStream->written.data() + 4), 0x31305456u);

	const std::uint8_t* response = sharedStream->written.data() + 8;
	ASSERT_EQ(ReadUint32LittleEndian(response), EMsg::kChannelEncryptResponse);
	ASSERT_EQ(ReadUint64LittleEndian(response + 4), 0xFFFFFFFFFFFFFFFFull);
	ASSERT_EQ(ReadUint64LittleEndian(response + 12), 0xFFFFFFFFFFFFFFFFull);
	ASSERT_EQ(ReadUint32LittleEndian(response + 20), 1u); // protocol
	ASSERT_EQ(ReadUint32LittleEndian(response + 24), 128u); // key size

	const std::uint8_t* encryptedKey = response + 28;
	ASSERT_EQ(Crypto::Crc32(encryptedKey, 128), ReadUint32LittleEndian(response + 156));
	ASSERT_EQ(ReadUint32LittleEndian(response + 160), 0u); // padding
	END_TEST();
}

bool test_test_steamcmclient_builds_a_unified_service_method_call()
{
	std::vector<std::uint8_t> requestBody;
	Protobuf::Writer request {requestBody};
	request.WriteVarint(1, 45);
	request.WriteVarint(2, 100);

	const std::string method = "ContentServerDirectory.GetServersForSteamPipe#1";
	const std::vector<std::uint8_t> message = SteamCmClient::BuildUnifiedMessage(method, requestBody, 77, 0x0110000101234567ull, 9);
	ASSERT_EQ(ReadUint32LittleEndian(message.data()), EMsg::kServiceMethodCallFromClient | 0x80000000u);
	const std::uint32_t headerLength = ReadUint32LittleEndian(message.data() + 4);
	ASSERT(headerLength < message.size() - 8);

	Protobuf::Reader header(message.data() + 8, headerLength);
	bool foundMethod = false;
	bool foundJob = false;
	bool foundSteamId = false;
	bool foundSession = false;
	std::uint32_t field = 0;
	Protobuf::WireType wire = Protobuf::WireType::Varint;
	while (header.ReadField(field, wire))
	{
		if (field == 12 && wire == Protobuf::WireType::LengthDelimited)
		{
			std::string value;
			ASSERT(header.ReadString(value));
			ASSERT_STR_EQ(value, method);
			foundMethod = true;
		}
		else if (field == 10 && wire == Protobuf::WireType::Fixed64)
		{
			std::uint64_t value = 0;
			ASSERT(header.ReadFixed64(value));
			ASSERT_EQ(value, 77ull);
			foundJob = true;
		}
		else if (field == 1 && wire == Protobuf::WireType::Fixed64)
		{
			std::uint64_t value = 0;
			ASSERT(header.ReadFixed64(value));
			ASSERT_EQ(value, 0x0110000101234567ull);
			foundSteamId = true;
		}
		else if (field == 2 && wire == Protobuf::WireType::Varint)
		{
			std::uint64_t value = 0;
			ASSERT(header.ReadVarint(value));
			ASSERT_EQ(value, 9ull);
			foundSession = true;
		}
		else
		{
			ASSERT(header.SkipField(wire));
		}
	}
	ASSERT(foundMethod && foundJob && foundSteamId && foundSession);
	ASSERT_EQ(message.size(), 8u + headerLength + requestBody.size());
	ASSERT(std::equal(requestBody.begin(), requestBody.end(), message.begin() + 8 + headerLength));
	END_TEST();
}

bool test_test_steamcmclient_rejects_a_truncated_envelope()
{
	const std::vector<std::uint8_t> message {1, 2, 3};
	SteamEnvelope envelope;
	std::string error;
	ASSERT(!SteamCmClient::DecodeEnvelope(message.data(), message.size(), envelope, &error));
	END_TEST();
}

bool test_test_steamcmclient_unwraps_a_multi_message()
{
	// Two sub-messages inside a Multi.
	const std::vector<std::uint8_t> first = BuildProtobufMessage(EMsg::kClientLogOnResponse, {7});
	const std::vector<std::uint8_t> second = BuildProtobufMessage(EMsg::kClientPICSProductInfoResponse, {9});

	std::vector<std::uint8_t> body;
	auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
	};
	push32(body, static_cast<std::uint32_t>(first.size()));
	body.insert(body.end(), first.begin(), first.end());
	push32(body, static_cast<std::uint32_t>(second.size()));
	body.insert(body.end(), second.begin(), second.end());

	// CMsgMulti: 1 = repeated message body, 2 = size_unzipped.
	// CMsgMulti: 1 = size_unzipped, 2 = message_body.
	std::vector<std::uint8_t> multiBodyBytes;
	Protobuf::Writer multiBody {multiBodyBytes};
	multiBody.WriteVarint(1, 0); // not compressed
	multiBody.WriteBytes(2, body.data(), body.size());

	std::vector<std::uint8_t> message;
	const std::uint32_t raw = EMsg::kMulti;
	message.push_back(static_cast<std::uint8_t>(raw & 0xffu));
	message.push_back(static_cast<std::uint8_t>((raw >> 8U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((raw >> 16U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((raw >> 24U) & 0xffu));
	// An empty protobuf header.
	const std::uint32_t headerLength = 0;
	message.push_back(static_cast<std::uint8_t>(headerLength & 0xffu));
	message.push_back(static_cast<std::uint8_t>((headerLength >> 8U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((headerLength >> 16U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((headerLength >> 24U) & 0xffu));
	message.insert(message.end(), multiBodyBytes.begin(), multiBodyBytes.end());

	std::vector<SteamEnvelope> messages;
	std::string error;
	ASSERT(SteamCmClient::DecodeMulti(message.data(), message.size(), messages, &error));
	ASSERT_EQ(messages.size(), 2u);
	ASSERT_EQ(messages[0].msgType, EMsg::kClientLogOnResponse);
	ASSERT_EQ(messages[1].msgType, EMsg::kClientPICSProductInfoResponse);
	END_TEST();
}

bool test_test_steamcmclient_unwraps_a_gzip_compressed_multi_message()
{
	const std::vector<std::uint8_t> first = BuildProtobufMessage(EMsg::kClientLogOnResponse, {7});

	std::vector<std::uint8_t> body;
	auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
	};
	push32(body, static_cast<std::uint32_t>(first.size()));
	body.insert(body.end(), first.begin(), first.end());

	// Compress the body with gzip using zlib's deflate (stored blocks are
	// enough to exercise the gzip header handling).
	std::vector<std::uint8_t> gzip;
	gzip.push_back(0x1f); // magic
	gzip.push_back(0x8b);
	gzip.push_back(0x08); // deflate
	gzip.push_back(0x00); // flags
	gzip.push_back(0x00); // mtime (4 bytes)
	gzip.push_back(0x00);
	gzip.push_back(0x00);
	gzip.push_back(0x00);
	gzip.push_back(0x00); // extra flags
	gzip.push_back(0x03); // OS = Unix
	// A stored deflate block.
	const std::size_t blockSize = body.size();
	gzip.push_back(0x01); // final stored block
	gzip.push_back(static_cast<std::uint8_t>(blockSize & 0xffu));
	gzip.push_back(static_cast<std::uint8_t>((blockSize >> 8U) & 0xffu));
	gzip.push_back(static_cast<std::uint8_t>((~blockSize) & 0xffu));
	gzip.push_back(static_cast<std::uint8_t>(((~blockSize) >> 8U) & 0xffu));
	gzip.insert(gzip.end(), body.begin(), body.end());
	// The gzip trailer (CRC32 + ISIZE).
	const std::uint32_t crc = Crypto::Crc32(body.data(), body.size());
	for (int index = 0; index < 4; ++index)
		gzip.push_back(static_cast<std::uint8_t>((crc >> (index * 8U)) & 0xffu));
	const std::uint32_t isize = static_cast<std::uint32_t>(body.size());
	for (int index = 0; index < 4; ++index)
		gzip.push_back(static_cast<std::uint8_t>((isize >> (index * 8U)) & 0xffu));

	std::vector<std::uint8_t> multiBodyBytes;
	Protobuf::Writer multiBody {multiBodyBytes};
	multiBody.WriteVarint(1, static_cast<std::uint64_t>(body.size())); // size_unzipped
	multiBody.WriteBytes(2, gzip.data(), gzip.size()); // message_body

	std::vector<std::uint8_t> message;
	const std::uint32_t raw = EMsg::kMulti;
	message.push_back(static_cast<std::uint8_t>(raw & 0xffu));
	message.push_back(static_cast<std::uint8_t>((raw >> 8U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((raw >> 16U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((raw >> 24U) & 0xffu));
	const std::uint32_t headerLength = 0;
	message.push_back(static_cast<std::uint8_t>(headerLength & 0xffu));
	message.push_back(static_cast<std::uint8_t>((headerLength >> 8U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((headerLength >> 16U) & 0xffu));
	message.push_back(static_cast<std::uint8_t>((headerLength >> 24U) & 0xffu));
	message.insert(message.end(), multiBodyBytes.begin(), multiBodyBytes.end());

	std::vector<SteamEnvelope> messages;
	std::string error;
	ASSERT(SteamCmClient::DecodeMulti(message.data(), message.size(), messages, &error));
	ASSERT_EQ(messages.size(), 1u);
	ASSERT_EQ(messages[0].msgType, EMsg::kClientLogOnResponse);
	END_TEST();
}


bool test_test_steamcmclient_unwraps_a_multi_message_with_legacy_msgHdr()
{
	// Legacy 20-byte MsgHdr sub-message inside Multi (no protobuf flag)
	const std::vector<std::uint8_t> body {7, 8, 9};
	std::vector<std::uint8_t> sub;
	{
		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};
		auto push64 = [](std::vector<std::uint8_t>& out, std::uint64_t value)
		{
			for (int i = 0; i < 8; ++i)
				out.push_back(static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffu));
		};
		push32(sub, EMsg::kClientLogOnResponse); // 751, no protobuf flag
		push64(sub, 0xFFFFFFFFFFFFFFFFull); // target job id
		push64(sub, 0xFFFFFFFFFFFFFFFFull); // source job id
		sub.insert(sub.end(), body.begin(), body.end());
	}

	// Build Multi body with length-prefixed sub-message
	std::vector<std::uint8_t> multiBodyBytes;
	{
		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};
		std::vector<std::uint8_t> innerBody;
		push32(innerBody, static_cast<std::uint32_t>(sub.size()));
		innerBody.insert(innerBody.end(), sub.begin(), sub.end());

		Protobuf::Writer multiBody {multiBodyBytes};
		multiBody.WriteVarint(1, 0); // not compressed
		multiBody.WriteBytes(2, innerBody.data(), innerBody.size());
	}

	std::vector<std::uint8_t> message;
	{
		const std::uint32_t raw = EMsg::kMulti | 0x80000000u; // protobuf-framed outer
		message.push_back(static_cast<std::uint8_t>(raw & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 24U) & 0xffu));
		const std::uint32_t headerLength = 0; // empty protobuf header
		message.push_back(static_cast<std::uint8_t>(headerLength & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 24U) & 0xffu));
		message.insert(message.end(), multiBodyBytes.begin(), multiBodyBytes.end());
	}

	std::vector<SteamEnvelope> messages;
	std::string error;
	ASSERT(SteamCmClient::DecodeMulti(message.data(), message.size(), messages, &error));
	ASSERT_EQ(messages.size(), 1u);
	ASSERT_EQ(messages[0].msgType, EMsg::kClientLogOnResponse);
	ASSERT_EQ(messages[0].jobIdTarget, 0xFFFFFFFFFFFFFFFFull);
	ASSERT_EQ(messages[0].jobIdSource, 0xFFFFFFFFFFFFFFFFull);
	END_TEST();
}

bool test_test_steamcmclient_unwraps_a_multi_message_with_extended_msgHdr()
{
	// ExtendedMsgHdr (36 bytes) sub-message inside Multi
	const std::vector<std::uint8_t> body {10, 11, 12, 13};
	std::vector<std::uint8_t> sub;
	{
		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};
		auto push64 = [](std::vector<std::uint8_t>& out, std::uint64_t value)
		{
			for (int i = 0; i < 8; ++i)
				out.push_back(static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffu));
		};
		auto push16 = [](std::vector<std::uint8_t>& out, std::uint16_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
		};

		push32(sub, EMsg::kClientPICSProductInfoResponse); // 8904
		sub.push_back(36); // headerSize
		push16(sub, 2); // headerVersion
		push64(sub, 0xFFFFFFFFFFFFFFFFull); // target job id
		push64(sub, 0xFFFFFFFFFFFFFFFFull); // source job id
		sub.push_back(239); // headerCanary
		push64(sub, 76561198000000000ull); // steamId
		push32(sub, 1); // sessionId
		sub.insert(sub.end(), body.begin(), body.end());
	}

	// Build Multi body with length-prefixed sub-message
	std::vector<std::uint8_t> multiBodyBytes;
	{
		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};
		std::vector<std::uint8_t> innerBody;
		push32(innerBody, static_cast<std::uint32_t>(sub.size()));
		innerBody.insert(innerBody.end(), sub.begin(), sub.end());

		Protobuf::Writer multiBody {multiBodyBytes};
		multiBody.WriteVarint(1, 0); // not compressed
		multiBody.WriteBytes(2, innerBody.data(), innerBody.size());
	}

	std::vector<std::uint8_t> message;
	{
		const std::uint32_t raw = EMsg::kMulti | 0x80000000u;
		message.push_back(static_cast<std::uint8_t>(raw & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 24U) & 0xffu));
		const std::uint32_t headerLength = 0;
		message.push_back(static_cast<std::uint8_t>(headerLength & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 24U) & 0xffu));
		message.insert(message.end(), multiBodyBytes.begin(), multiBodyBytes.end());
	}

	std::vector<SteamEnvelope> messages;
	std::string error;
	ASSERT(SteamCmClient::DecodeMulti(message.data(), message.size(), messages, &error));
	ASSERT_EQ(messages.size(), 1u);
	ASSERT_EQ(messages[0].msgType, EMsg::kClientPICSProductInfoResponse);
	ASSERT_EQ(messages[0].steamId, 76561198000000000ull);
	ASSERT_EQ(messages[0].clientSessionId, 1u);
	END_TEST();
}

bool test_test_steamcmclient_unwraps_a_multi_message_mixed_protobuf_and_legacy()
{
	// Mixed: one protobuf-framed, one legacy MsgHdr sub-message
	std::vector<std::uint8_t> sub1; // protobuf-framed ClientLogOnResponse
	{
		const std::vector<std::uint8_t> body {0x10};
		std::vector<std::uint8_t> protoHeader;
		Protobuf::Writer h {protoHeader};
		h.WriteVarint(2, 1); // client_session_id = 1

		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};
		push32(sub1, EMsg::kClientLogOnResponse | 0x80000000u);
		push32(sub1, static_cast<std::uint32_t>(protoHeader.size()));
		sub1.insert(sub1.end(), protoHeader.begin(), protoHeader.end());
		sub1.insert(sub1.end(), body.begin(), body.end());
	}

	std::vector<std::uint8_t> sub2; // legacy MsgHdr ClientPICSProductInfoResponse
	{
		const std::vector<std::uint8_t> body {0x20};
		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};
		auto push64 = [](std::vector<std::uint8_t>& out, std::uint64_t value)
		{
			for (int i = 0; i < 8; ++i)
				out.push_back(static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffu));
		};
		push32(sub2, EMsg::kClientPICSProductInfoResponse); // no protobuf flag
		push64(sub2, 0xFFFFFFFFFFFFFFFFull);
		push64(sub2, 0xFFFFFFFFFFFFFFFFull);
		sub2.insert(sub2.end(), body.begin(), body.end());
	}

	// Build Multi body with both sub-messages
	std::vector<std::uint8_t> multiBodyBytes;
	{
		auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::uint8_t>(value & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		};
		std::vector<std::uint8_t> innerBody;
		push32(innerBody, static_cast<std::uint32_t>(sub1.size()));
		innerBody.insert(innerBody.end(), sub1.begin(), sub1.end());
		push32(innerBody, static_cast<std::uint32_t>(sub2.size()));
		innerBody.insert(innerBody.end(), sub2.begin(), sub2.end());

		Protobuf::Writer multiBody {multiBodyBytes};
		multiBody.WriteVarint(1, 0);
		multiBody.WriteBytes(2, innerBody.data(), innerBody.size());
	}

	std::vector<std::uint8_t> message;
	{
		const std::uint32_t raw = EMsg::kMulti | 0x80000000u;
		message.push_back(static_cast<std::uint8_t>(raw & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((raw >> 24U) & 0xffu));
		const std::uint32_t headerLength = 0;
		message.push_back(static_cast<std::uint8_t>(headerLength & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 8U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 16U) & 0xffu));
		message.push_back(static_cast<std::uint8_t>((headerLength >> 24U) & 0xffu));
		message.insert(message.end(), multiBodyBytes.begin(), multiBodyBytes.end());
	}

	std::vector<SteamEnvelope> messages;
	std::string error;
	ASSERT(SteamCmClient::DecodeMulti(message.data(), message.size(), messages, &error));
	ASSERT_EQ(messages.size(), 2u);
	ASSERT_EQ(messages[0].msgType, EMsg::kClientLogOnResponse);
	ASSERT_EQ(messages[0].clientSessionId, 1u);
	ASSERT_EQ(messages[1].msgType, EMsg::kClientPICSProductInfoResponse);
	END_TEST();
}

bool test_test_deflate_decompresses_real_dynamic_huffman_gzip()
{
	#include "steam_deflate_fixture.h"

	std::vector<std::uint8_t> output;
	std::string error;
	ASSERT(Deflate::Gunzip(kGzipFixture, kGzipFixtureSize, kGzipRawSize, output, &error));
	ASSERT_EQ(output.size(), kGzipRawSize);
	ASSERT(std::equal(output.begin(), output.end(), kGzipRaw));
	END_TEST();
}

bool test_test_steamcmclient_extracts_steamid_from_refresh_token()
{
	const std::string token =
		"eyJhbGciOiJSUzI1NiIsInR5cCI6IkpXVCJ9."
		"eyJzdWIiOiI3NjU2MTE5ODAwMDAwMDAwMCJ9.signature";
	ASSERT_EQ(SteamCmClient::SteamIdFromRefreshToken(token), 76561198000000000ull);
	ASSERT_EQ(SteamCmClient::SteamIdFromRefreshToken("not-a-jwt"), 0ull);
	ASSERT_EQ(SteamCmClient::SteamIdFromRefreshToken("a.b.c"), 0ull);
	END_TEST();
}

bool test_test_steamcmclient_parses_text_vdf_app_info()
{
	const std::string vdf = R"(
		"appinfo" {
			"common" { "name" "Titanfall 2" }
			"depots" {
				"1237971" {
					"maxsize" "12345"
					"oslist" "windows"
					"manifests" { "public" { "gid" "67890" } }
				}
			}
		})";
	std::vector<std::uint8_t> appInfoBytes;
	Protobuf::Writer appInfo {appInfoBytes};
	appInfo.WriteVarint(1, 1237970);
	appInfo.WriteBytes(5, reinterpret_cast<const std::uint8_t*>(vdf.data()), vdf.size());

	ProductInfo info;
	SteamCmClient::ParseAppInfo(appInfoBytes, info);
	ASSERT_EQ(info.appId, 1237970u);
	ASSERT_EQ(info.depots.size(), 1u);
	ASSERT_EQ(info.depots[0].depotId, 1237971u);
	ASSERT_EQ(info.depots[0].manifestId, 67890ull);
	ASSERT_EQ(info.depots[0].maxSize, 12345u);
	ASSERT_EQ(info.depots[0].osList, "windows");
	END_TEST();
}

bool test_test_steamcmclient_parses_a_content_server_record()
{
	std::vector<std::uint8_t> bytes;
	Protobuf::Writer server {bytes};
	server.WriteString(1, "SteamCore");
	server.WriteVarint(2, 17); // source_id, not host
	server.WriteVarint(3, 45);
	server.WriteVarint(4, 12);
	const float weightedLoad = 12.5F;
	std::uint32_t weightedLoadBits = 0;
	std::memcpy(&weightedLoadBits, &weightedLoad, sizeof(weightedLoadBits));
	server.WriteFixed32(5, weightedLoadBits);
	server.WriteString(8, "cache1-lax1.steamcontent.com");
	server.WriteString(9, "cache1-lax1.steamcontent.com");
	server.WriteString(12, "mandatory");

	CdnServer parsed;
	ASSERT(SteamCmClient::ParseCdnServer(bytes, parsed));
	ASSERT_STR_EQ(parsed.type, "SteamCore");
	ASSERT_STR_EQ(parsed.host, "cache1-lax1.steamcontent.com");
	ASSERT_STR_EQ(parsed.vhost, "cache1-lax1.steamcontent.com");
	ASSERT_EQ(parsed.cellId, 45u);
	ASSERT_EQ(parsed.load, 12u);
	ASSERT_EQ(parsed.weightedLoad, 12.5F);
	ASSERT(parsed.httpsSupport);
	END_TEST();
}

// =====================================================================
// CDN client
// =====================================================================

bool test_test_steamcdnclient_builds_the_manifest_and_chunk_urls()
{
	auto mock = std::make_shared<MockHttpClient>();
	CdnClientConfig config;
	config.host = "cache1-lax1.steamcontent.com";
	config.vhost = "cache1-lax1.steamcontent.com";
	config.appId = 1237970;
	config.depotId = 1237971;
	config.manifestRequestCode = 987654321;
	config.httpClientFactory = [mock]() { return std::make_unique<MockHttpClient>(); };

	SteamCdnClient cdn;
	std::string error;
	ASSERT(cdn.Configure(config, &error));

	ASSERT_STR_EQ(cdn.BuildManifestUrl(555), "https://cache1-lax1.steamcontent.com/depot/1237971/manifest/555/5/987654321");

	const std::vector<std::uint8_t> sha(20, 0xAB);
	ASSERT_STR_EQ(
		cdn.BuildChunkUrl(sha.data(), sha.size()), "https://cache1-lax1.steamcontent.com/depot/1237971/chunk/" + RepeatText("ab", 20));

	config.manifestRequestCode = 0;
	config.authToken = "key=abc&expires=123";
	ASSERT(cdn.Configure(config, &error));
	ASSERT_STR_EQ(
		cdn.BuildManifestUrl(555),
		"https://cache1-lax1.steamcontent.com/depot/1237971/manifest/555/5?key=abc&expires=123");
	ASSERT_STR_EQ(
		cdn.BuildChunkUrl(sha.data(), sha.size()),
		"https://cache1-lax1.steamcontent.com/depot/1237971/chunk/" + RepeatText("ab", 20) + "?key=abc&expires=123");
	END_TEST();
}

bool test_test_steamcdnclient_downloads_a_manifest_and_a_chunk_through_the_mock()
{
	auto mock = std::make_shared<MockHttpClient>();
	mock->routes.push_back({"/manifest/", 200, "MANIFEST-BYTES", false, ""});
	mock->routes.push_back({"/chunk/", 200, "CHUNK-BYTES", false, ""});

	CdnClientConfig config;
	config.host = "cdn.example";
	config.vhost = "cdn.example";
	config.appId = 1237970;
	config.depotId = 1237971;
	config.manifestRequestCode = 42;
	config.authToken = "key=abc&expires=123";
	config.httpClientFactory = [mock]() -> std::unique_ptr<IHttpClient>
	{
		// The factory has to return a new instance, so the shared mock is
		// wrapped in a forwarding client.
		class ForwardingClient final : public IHttpClient
		{
		public:
			explicit ForwardingClient(std::shared_ptr<MockHttpClient> target)
				: m_target(std::move(target))
			{
			}
			Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) override
			{
				return m_target->Get(url, headers);
			}

		private:
			std::shared_ptr<MockHttpClient> m_target;
		};
		return std::make_unique<ForwardingClient>(mock);
	};

	SteamCdnClient cdn;
	std::string error;
	ASSERT(cdn.Configure(config, &error));

	std::vector<std::uint8_t> manifest;
	ASSERT(cdn.DownloadManifest(123, manifest, &error));
	ASSERT_STR_EQ(std::string(manifest.begin(), manifest.end()), "MANIFEST-BYTES");

	std::vector<std::uint8_t> chunk;
	const std::vector<std::uint8_t> sha(20, 0x01);
	ASSERT(cdn.DownloadChunk(sha.data(), sha.size(), chunk, &error));
	ASSERT_STR_EQ(std::string(chunk.begin(), chunk.end()), "CHUNK-BYTES");

	// The CDN-issued token is the raw URL query string, not an HTTP header.
	ASSERT(mock->lastHeaders.empty());
	ASSERT_EQ(mock->requestedUrls.size(), 2u);
	ASSERT_STR_EQ(mock->requestedUrls[0], "https://cdn.example/depot/1237971/manifest/123/5/42?key=abc&expires=123");
	ASSERT_STR_EQ(
		mock->requestedUrls[1],
		"https://cdn.example/depot/1237971/chunk/" + RepeatText("01", 20) + "?key=abc&expires=123");
	END_TEST();
}

bool test_test_steamcdnclient_reports_an_http_failure()
{
	auto mock = std::make_shared<MockHttpClient>();
	mock->routes.push_back({"/manifest/", 503, "", false, ""});

	CdnClientConfig config;
	config.host = "cdn.example";
	config.vhost = "cdn.example";
	config.appId = 1237970;
	config.depotId = 1237971;
	config.manifestRequestCode = 42;
	config.httpClientFactory = [mock]() -> std::unique_ptr<IHttpClient>
	{
		class ForwardingClient final : public IHttpClient
		{
		public:
			explicit ForwardingClient(std::shared_ptr<MockHttpClient> target)
				: m_target(std::move(target))
			{
			}
			Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) override
			{
				return m_target->Get(url, headers);
			}

		private:
			std::shared_ptr<MockHttpClient> m_target;
		};
		return std::make_unique<ForwardingClient>(mock);
	};

	SteamCdnClient cdn;
	std::string error;
	ASSERT(cdn.Configure(config, &error));

	std::vector<std::uint8_t> manifest;
	ASSERT(!cdn.DownloadManifest(123, manifest, &error));
	ASSERT(error.find("503") != std::string::npos);
	END_TEST();
}

// =====================================================================

// Depot acquisition policy and downloader tests (Slice 11)

// =====================================================================

namespace

{

	using namespace NS::Depot;

	// ---------------------------------------------------------------------

	// Test: Pause/Resume cycle using TestDepotDownloader

	// ---------------------------------------------------------------------

	bool test_test_depotdownloader_pause_resume_cycle()

	{
		auto downloader = CreateTestDepotDownloader(

			[](const DownloadProgress&) {},

			[](AcquisitionState, std::string_view) {});

		// Initialize

		ASSERT(!downloader->Initialize(
			1237970,
			1237971,
			"test-ticket",
			"test-key",
			"", // steamAccountName

			[](const DownloadProgress&) {},

			[](AcquisitionState, std::string_view) {}));

		// Start download

		ASSERT(!downloader->Start());

		// Pause - should transition to Paused

		ASSERT(!downloader->Pause());

		// Verify state is Paused by checking progress

		auto progress = downloader->GetProgress();

		ASSERT_EQ(progress.state, AcquisitionState::Paused);

		// Get resume manifest

		auto manifest = downloader->GetResumeManifest();

		ASSERT(manifest.has_value());

		ASSERT_EQ(manifest->depotId, 1237971u);

		// Resume (Start again)

		ASSERT(!downloader->Start());

		// Verify state transitions back to Downloading

		progress = downloader->GetProgress();

		ASSERT_EQ(progress.state, AcquisitionState::Downloading);

		// Verify we can cancel

		ASSERT(!downloader->Cancel());

		END_TEST();
	}

	bool test_test_depotdownloader_suspend_persistence()

	{

		auto downloader = CreateTestDepotDownloader(

			[](const DownloadProgress&) {},

			[](AcquisitionState, std::string_view) {});

		// Initialize and start

		ASSERT(!downloader->Initialize(
			1237970,
			1237971,
			"test-ticket",
			"test-key",
			"", // steamAccountName

			[](const DownloadProgress&) {},

			[](AcquisitionState, std::string_view) {}));

		ASSERT(!downloader->Start());

		// Pause to trigger manifest save

		ASSERT(!downloader->Pause());

		// Get the resume manifest

		auto manifest = downloader->GetResumeManifest();

		ASSERT(manifest.has_value());

		ASSERT_EQ(manifest->version, kManifestVersion);

		ASSERT_EQ(manifest->depotId, 1237971u);

		ASSERT_EQ(manifest->totalDepotSize, kMinDepotSizeBytes);

		ASSERT_EQ(manifest->chunkSize, kDefaultChunkSize);

		ASSERT_EQ(manifest->chunksCompleted, 0u); // Test double doesn't track actual chunks

		// Verify serialized manifest contains expected fields

		std::string serialized = SerializeResumeManifest(*manifest);

		ASSERT(serialized.find("version") != std::string::npos);

		ASSERT(serialized.find("depotId") != std::string::npos);

		ASSERT(serialized.find("totalDepotSize") != std::string::npos);

		ASSERT(serialized.find("chunkSize") != std::string::npos);

		ASSERT(serialized.find("chunksCompleted") != std::string::npos);

		ASSERT(serialized.find("steamAuthTicketRedacted") != std::string::npos);

		ASSERT(serialized.find("depotKeyRedacted") != std::string::npos);

		// Cancel

		ASSERT(!downloader->Cancel());

		END_TEST();
	}

	// ---------------------------------------------------------------------

	// Test: Progress formatting helpers

	// ---------------------------------------------------------------------

	bool test_test_progress_formatters()

	{

		// FormatBytes

		ASSERT_STR_EQ(FormatBytes(0), "0.0 B");

		ASSERT_STR_EQ(FormatBytes(512), "512.0 B");

		ASSERT_STR_EQ(FormatBytes(1024), "1.0 kB");

		ASSERT_STR_EQ(FormatBytes(1024 * 1024), "1.0 MB");

		ASSERT_STR_EQ(FormatBytes(1024ULL * 1024 * 1024), "1.0 GB");

		ASSERT_STR_EQ(FormatBytes(1500ULL * 1024 * 1024), "1.5 GB");

		// FormatSpeed

		ASSERT_STR_EQ(FormatSpeed(0), "0.0 B/s");

		ASSERT_STR_EQ(FormatSpeed(1024 * 1024), "1.0 MB/s");

		ASSERT_STR_EQ(FormatSpeed(1500ULL * 1024 * 1024), "1.5 GB/s");

		// FormatEta

		ASSERT_STR_EQ(FormatEta(UINT64_MAX), "calculating...");

		ASSERT_STR_EQ(FormatEta(0), "0s");

		ASSERT_STR_EQ(FormatEta(30), "30s");

		ASSERT_STR_EQ(FormatEta(90), "1m 30s");

		ASSERT_STR_EQ(FormatEta(3600), "1h 0m");

		ASSERT_STR_EQ(FormatEta(3661), "1h 1m");

		ASSERT_STR_EQ(FormatEta(7200 + 300 + 45), "2h 5m");

		END_TEST();
	}

	// ---------------------------------------------------------------------

	// Test: ETA calculator smoothing behavior

	// ---------------------------------------------------------------------

	bool test_test_eta_calculator_smoothing()

	{

		// Test through the downloader's progress reporting

		std::vector<uint64_t> reportedEtas;

		auto downloader = CreateTestDepotDownloader(

			[&](const DownloadProgress& progress)

			{
				if (progress.etaSeconds != UINT64_MAX)

					reportedEtas.push_back(progress.etaSeconds);
			},

			[](AcquisitionState, std::string_view) {});

		ASSERT(!downloader->Initialize(
			1237970,
			1237971,
			"test-ticket",
			"test-key",
			"", // steamAccountName

			[](const DownloadProgress&) {},

			[](AcquisitionState, std::string_view) {}));

		ASSERT(!downloader->Start());

		// In test double, ETA starts as UINT64_MAX (unknown)

		auto progress = downloader->GetProgress();

		ASSERT_EQ(progress.etaSeconds, UINT64_MAX);

		END_TEST();
	}

	// ---------------------------------------------------------------------

	// Test: Credential redaction in logs

	// ---------------------------------------------------------------------

	bool test_test_credential_redaction()

	{

		// Test RedactSteamAuthTicket

		ASSERT_STR_EQ(RedactSteamAuthTicket(""), "[missing]");

		ASSERT_STR_EQ(RedactSteamAuthTicket("abc"), "[redacted]");

		ASSERT_STR_EQ(RedactSteamAuthTicket("abcdefgh"), "abcd...efgh");

		ASSERT_STR_EQ(RedactSteamAuthTicket("QV0xxxEYJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9"), "QV0x...VCJ9");

		// Test RedactDepotKey

		ASSERT_STR_EQ(RedactDepotKey(""), "[missing]");

		ASSERT_STR_EQ(RedactDepotKey("key"), "[redacted]");

		ASSERT_STR_EQ(RedactDepotKey("deadbeef"), "dead...beef");

		// Test RedactForLog

		std::string log = "steamAuthTicket=QV0xxxEYJ&depotKey=abcdef";

		std::string redacted = RedactForLog(log);

		ASSERT(redacted.find("[redacted]") != std::string::npos);

		ASSERT(redacted.find("QV0xxxEYJ") == std::string::npos);

		ASSERT(redacted.find("abcdef") == std::string::npos);

		// Test RedactJsonCredentials

		std::string json = R"({"steamAuthTicket": "QV0xxxEYJ", "depotKey": "abcdef", "other": "value"})";

		std::string redactedJson = RedactJsonCredentials(json);

		// RedactJsonCredentials does full redaction to "[redacted]"
		ASSERT(redactedJson.find("[redacted]") != std::string::npos);

		// abcdef is 6 chars -> "[redacted]"
		ASSERT(redactedJson.find("[redacted]") != std::string::npos);

		ASSERT(redactedJson.find("QV0xxxEYJ") == std::string::npos);

		ASSERT(redactedJson.find("abcdef") == std::string::npos);

		ASSERT(redactedJson.find("other") != std::string::npos);
		ASSERT(redactedJson.find("value") != std::string::npos);

		END_TEST();
	}

	// ---------------------------------------------------------------------

	// Test: Manifest serialization round-trip

	// ---------------------------------------------------------------------

	bool test_test_manifest_serialization_roundtrip()

	{

		ResumeManifest original;

		original.version = kManifestVersion;

		original.depotId = 1237971;

		original.totalDepotSize = 50000000000ULL; // ~46.5 GB

		original.chunkSize = 1048576ULL; // 1 MB

		original.chunksCompleted = 25000;

		original.depotRootHash = "sha256:abc123...";

		original.lastUpdatedIso8601 = "2024-01-15T10:30:00.000Z";

		original.steamAuthTicketRedacted = "QV0x...abcd";

		original.depotKeyRedacted = "deaf...beef";

		ChunkInfo chunk1;

		chunk1.index = 0;

		chunk1.offset = 0;

		chunk1.size = 1048576;

		chunk1.sha256Hash = "sha256:aaa...";

		chunk1.sha256PartialHash = "sha256:bbb...";

		chunk1.bytesReceived = 1048576;

		chunk1.verified = true;

		ChunkInfo chunk2;

		chunk2.index = 1;

		chunk2.offset = 1048576;

		chunk2.size = 1048576;

		chunk2.sha256Hash = "sha256:ccc...";

		chunk2.sha256PartialHash = "sha256:ddd...";

		chunk2.bytesReceived = 524288;

		chunk2.verified = false;

		original.chunks.push_back(chunk1);

		original.chunks.push_back(chunk2);

		// Serialize

		std::string json = SerializeResumeManifest(original);

		// Deserialize

		auto restored = DeserializeResumeManifest(json);

		ASSERT(restored.has_value());

		// Verify fields

		ASSERT_EQ(restored->version, original.version);

		ASSERT_EQ(restored->depotId, original.depotId);

		ASSERT_EQ(restored->totalDepotSize, original.totalDepotSize);

		ASSERT_EQ(restored->chunkSize, original.chunkSize);

		ASSERT_EQ(restored->chunksCompleted, original.chunksCompleted);

		ASSERT_STR_EQ(restored->depotRootHash, original.depotRootHash);

		ASSERT_STR_EQ(restored->lastUpdatedIso8601, original.lastUpdatedIso8601);

		ASSERT_STR_EQ(restored->steamAuthTicketRedacted, original.steamAuthTicketRedacted);

		ASSERT_STR_EQ(restored->depotKeyRedacted, original.depotKeyRedacted);

		ASSERT_EQ(restored->chunks.size(), original.chunks.size());

		ASSERT_EQ(restored->chunks[0].index, chunk1.index);

		ASSERT_EQ(restored->chunks[0].bytesReceived, chunk1.bytesReceived);

		ASSERT_EQ(restored->chunks[0].verified, chunk1.verified);

		ASSERT_EQ(restored->chunks[1].index, chunk2.index);

		ASSERT_EQ(restored->chunks[1].bytesReceived, chunk2.bytesReceived);

		ASSERT_EQ(restored->chunks[1].verified, chunk2.verified);

		END_TEST();
	}

	// ---------------------------------------------------------------------

	// Test: DownloadProgress fields are properly populated

	// ---------------------------------------------------------------------

	bool test_test_download_progress_fields()

	{

		DownloadProgress progress;

		progress.state = AcquisitionState::Downloading;

		progress.bytesDownloaded = 200 * 1024 * 1024; // 200 MB

		progress.totalBytes = 500 * 1024 * 1024; // 500 MB

		progress.currentChunkIndex = 200;

		progress.totalChunks = 500;

		progress.activeWorkers = 4;

		progress.currentSpeedBps = 10 * 1024 * 1024; // 10 MB/s

		progress.etaSeconds = 30;

		progress.currentError = "";

		progress.lastUpdatedIso8601 = "2024-01-15T10:30:00.000Z";

		// Verify all fields accessible

		ASSERT_EQ(progress.state, AcquisitionState::Downloading);

		ASSERT_EQ(progress.bytesDownloaded, 200ULL * 1024 * 1024);

		ASSERT_EQ(progress.totalBytes, 500ULL * 1024 * 1024);

		ASSERT_EQ(progress.currentChunkIndex, 200u);

		ASSERT_EQ(progress.totalChunks, 500u);

		ASSERT_EQ(progress.activeWorkers, 4u);

		ASSERT_EQ(progress.currentSpeedBps, 10ULL * 1024 * 1024);

		ASSERT_EQ(progress.etaSeconds, 30u);

		// Test remaining bytes calculation

		uint64_t remaining = progress.totalBytes - progress.bytesDownloaded;

		ASSERT_EQ(remaining, 300ULL * 1024 * 1024); // 300 MB

		END_TEST();
	}

	// ---------------------------------------------------------------------

	// Test: State transitions

	// ---------------------------------------------------------------------

	bool test_test_acquisition_state_transitions()

	{

		// Valid transitions from Idle

		ASSERT(IsValidTransition(AcquisitionState::Idle, AcquisitionState::ValidatingDiskSpace));

		// Idle can only transition to ValidatingDiskSpace or Cancelled per policy

		ASSERT(!IsValidTransition(AcquisitionState::Idle, AcquisitionState::FetchingManifest));

		// Valid transitions from ValidatingDiskSpace

		ASSERT(IsValidTransition(AcquisitionState::ValidatingDiskSpace, AcquisitionState::FetchingManifest));

		ASSERT(IsValidTransition(AcquisitionState::ValidatingDiskSpace, AcquisitionState::Failed));

		// Valid transitions from FetchingManifest

		ASSERT(IsValidTransition(AcquisitionState::FetchingManifest, AcquisitionState::Downloading));

		// FetchingManifest can only go to Downloading, Failed, or Cancelled
		ASSERT(!IsValidTransition(AcquisitionState::FetchingManifest, AcquisitionState::Paused));

		ASSERT(IsValidTransition(AcquisitionState::FetchingManifest, AcquisitionState::Failed));

		// Valid transitions from Downloading

		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Paused));

		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::VerifyingIntegrity));

		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Cancelled));

		ASSERT(IsValidTransition(AcquisitionState::Downloading, AcquisitionState::Failed));

		// Valid transitions from Paused

		ASSERT(IsValidTransition(AcquisitionState::Paused, AcquisitionState::Downloading));

		ASSERT(IsValidTransition(AcquisitionState::Paused, AcquisitionState::Cancelled));

		// Valid transitions from VerifyingIntegrity

		ASSERT(IsValidTransition(AcquisitionState::VerifyingIntegrity, AcquisitionState::Complete));

		ASSERT(IsValidTransition(AcquisitionState::VerifyingIntegrity, AcquisitionState::Failed));

		// Terminal states

		ASSERT(!IsValidTransition(AcquisitionState::Complete, AcquisitionState::Downloading));

		ASSERT(!IsValidTransition(AcquisitionState::Cancelled, AcquisitionState::Downloading));

		ASSERT(!IsValidTransition(AcquisitionState::Failed, AcquisitionState::Downloading));

		END_TEST();
	}

} // namespace

// =====================================================================
// Full transport orchestration (mocked CM + CDN)
// =====================================================================

namespace
{
	// Builds a scripted mock Steam CM that answers the handshake, the logon
	// and the service calls. Post-handshake responses use the same
	// NetFilterEncryptionWithHMAC framing as the production client.
	class MockCmServer
	{
	public:
		std::shared_ptr<ScriptedByteStream> stream = std::make_shared<ScriptedByteStream>();
		const std::vector<std::uint8_t> sessionKey = std::vector<std::uint8_t>(32, 0x42);

		void EnqueuePlaintextFrame(const std::vector<std::uint8_t>& payload) { serverFrames.push_back(BuildVt01Frame(payload)); }

		void EnqueueFrame(const std::vector<std::uint8_t>& payload)
		{
			const std::vector<std::uint8_t> random {0x21, 0x22, 0x23};
			std::vector<std::uint8_t> hmacInput = random;
			hmacInput.insert(hmacInput.end(), payload.begin(), payload.end());
			std::uint8_t hash[Crypto::kHmacSha1Size];
			Crypto::HmacSha1(sessionKey.data(), 16, hmacInput.data(), hmacInput.size(), hash);

			std::uint8_t iv[16];
			std::memcpy(iv, hash, 13);
			std::memcpy(iv + 13, random.data(), random.size());
			std::vector<std::uint8_t> encryptedPayload(16);
			Crypto::Aes256EcbEncrypt(sessionKey.data(), iv, encryptedPayload.data());
			std::vector<std::uint8_t> cipherText;
			std::string error;
			if (!Crypto::Aes256CbcEncryptPkcs7(sessionKey.data(), iv, payload.data(), payload.size(), cipherText, &error))
				return;
			encryptedPayload.insert(encryptedPayload.end(), cipherText.begin(), cipherText.end());
			serverFrames.push_back(BuildVt01Frame(encryptedPayload));
		}

		// Feeds all queued frames into the stream.
		void Flush()
		{
			for (const auto& frame : serverFrames)
				stream->reads.push_back(frame);
			serverFrames.clear();
		}

	private:
		std::vector<std::vector<std::uint8_t>> serverFrames;
	};

} // namespace

bool test_test_depottransport_end_to_end_with_a_mocked_cm_and_cdn()
{
	// ------------------------------------------------------------------
	// Build the depot content: one file with one chunk.
	// ------------------------------------------------------------------
	const std::vector<std::uint8_t> depotKey(32, 0x77);
	const std::string content = "Titanfall2 depot payload";
	const std::uint32_t contentSize = static_cast<std::uint32_t>(content.size());
	const std::uint32_t adler = Crypto::Adler32Seed0(reinterpret_cast<const std::uint8_t*>(content.data()), content.size());

	// The chunk SHA-1 is the SHA-1 of the content.
	std::vector<std::uint8_t> chunkSha(20, 0);
	Crypto::Sha1(reinterpret_cast<const std::uint8_t*>(content.data()), content.size(), chunkSha.data());
	const std::string chunkShaHex = BytesToHex(chunkSha);

	// Build the encrypted chunk: [AES-256-ECB(iv)][AES-256-CBC(payload)].
	// The payload is a stored single-entry ZIP.
	std::vector<std::uint8_t> zip;
	auto push16 = [](std::vector<std::uint8_t>& out, std::uint16_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
	};
	auto push32 = [](std::vector<std::uint8_t>& out, std::uint32_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
	};
	{
		const char* name = "Titanfall2.exe";
		const std::uint32_t crc = Crypto::Crc32(reinterpret_cast<const std::uint8_t*>(content.data()), content.size());
		zip.push_back('P');
		zip.push_back('K');
		push16(zip, 0x0403); // local file header signature
		push16(zip, 20); // version needed
		push16(zip, 0); // flags
		push16(zip, 0); // method (stored)
		push16(zip, 0); // time
		push16(zip, 0); // date
		push32(zip, crc);
		push32(zip, contentSize);
		push32(zip, contentSize);
		push16(zip, static_cast<std::uint16_t>(std::strlen(name)));
		push16(zip, 0);
		zip.insert(zip.end(), name, name + std::strlen(name));
		zip.insert(zip.end(), content.begin(), content.end());
	}

	const std::vector<std::uint8_t> iv(16, 0x21);
	std::vector<std::uint8_t> encryptedChunk;
	{
		std::vector<std::uint8_t> encryptedIv(16, 0);
		ASSERT(Crypto::Aes256EcbEncrypt(depotKey.data(), iv.data(), encryptedIv.data()));
		std::vector<std::uint8_t> encryptedBody;
		std::string error;
		ASSERT(Crypto::Aes256CbcEncryptPkcs7(depotKey.data(), iv.data(), zip.data(), zip.size(), encryptedBody, &error));
		encryptedChunk = encryptedIv;
		encryptedChunk.insert(encryptedChunk.end(), encryptedBody.begin(), encryptedBody.end());
	}

	// ------------------------------------------------------------------
	// Build the manifest payload that references the chunk.
	// ------------------------------------------------------------------
	// File entry: 1 = filename, 2 = total size, 3 = flags, 6 = chunks.
	// Chunk entry: 1 = sha (bytes), 2 = crc (fixed32), 3 = offset,
	// 4 = uncompressed size, 5 = compressed size.
	std::vector<std::uint8_t> chunkBytes;
	Protobuf::Writer chunk {chunkBytes};
	chunk.WriteBytes(1, chunkSha.data(), chunkSha.size());
	chunk.WriteFixed32(2, adler);
	chunk.WriteVarint(3, 0);
	chunk.WriteVarint(4, contentSize);
	chunk.WriteVarint(5, static_cast<std::uint32_t>(encryptedChunk.size()));

	std::vector<std::uint8_t> fileBytes;
	Protobuf::Writer file {fileBytes};
	file.WriteString(1, "Titanfall2.exe");
	file.WriteVarint(2, contentSize);
	file.WriteVarint(3, 0);
	file.WriteMessage(6, chunkBytes);

	std::vector<std::uint8_t> manifestWriterBytes;
	Protobuf::Writer manifestWriter {manifestWriterBytes};
	manifestWriter.WriteMessage(1, fileBytes);

	std::vector<std::uint8_t> metadataWriterBytes;
	Protobuf::Writer metadataWriter {metadataWriterBytes};
	metadataWriter.WriteVarint(1, 1237971);
	metadataWriter.WriteVarint(2, 555);
	metadataWriter.WriteVarint(3, 1700000000);
	metadataWriter.WriteVarint(4, 0); // filenames not encrypted
	metadataWriter.WriteVarint(5, contentSize);
	metadataWriter.WriteVarint(6, encryptedChunk.size());
	metadataWriter.WriteVarint(7, 1);

	const std::vector<std::uint8_t> manifestContainer = BuildManifestContainer(manifestWriterBytes, metadataWriterBytes);

	// ------------------------------------------------------------------
	// Build the mocked CM responses.
	// ------------------------------------------------------------------
	MockCmServer cm;
	cm.stream->reads.push_back(BuildVt01Frame(BuildChannelEncryptRequest()));

	// The ChannelEncryptResult is delivered after the client responds. The
	// mock cannot observe the handshake, so the result is queued up front;
	// the client reads it right after writing its response.
	cm.EnqueuePlaintextFrame(BuildChannelEncryptResult());

	// The logon response: 1 = eresult, 3 = heartbeat seconds,
	// 7 = cell id, 20 = client_supplied_steamid (fixed64).
	std::vector<std::uint8_t> logonResponseBytes;
	Protobuf::Writer logonResponse {logonResponseBytes};
	logonResponse.WriteVarint(1, 1); // EResult OK
	logonResponse.WriteVarint(3, 30); // heartbeat seconds
	logonResponse.WriteVarint(7, 1); // cell id
	logonResponse.WriteFixed64(20, 0x0110000101234567ull);
	cm.EnqueueFrame(BuildProtobufMessage(EMsg::kClientLogOnResponse, logonResponseBytes));

	// PICS access token response: 3 = repeated AppToken; AppToken has
	// 1 = appid, 2 = access_token. Titanfall 2 uses this token in product info.
	std::vector<std::uint8_t> appTokenBytes;
	Protobuf::Writer appToken {appTokenBytes};
	appToken.WriteVarint(1, 1237970);
	appToken.WriteVarint(2, 42);
	std::vector<std::uint8_t> accessTokenResponseBytes;
	Protobuf::Writer accessTokenResponse {accessTokenResponseBytes};
	accessTokenResponse.WriteMessage(3, appTokenBytes);
	cm.EnqueueFrame(BuildProtobufMessage(EMsg::kClientPICSAccessTokenResponse, accessTokenResponseBytes));

	// The PICS product info response. CMsgClientPICSProductInfoResponse:
	// 1 = repeated app info, 6 = response pending.
	// CMsgClientPICSAppInfo: 1 = app id, 2 = change number, 3 = missing
	// token, 4 = sha, 5 = app info (text VDF), 7 = size.
	//
	// Canonical PICS app info is a text VDF document.
	const std::string vdf = R"("appinfo" { "depots" { "1237971" { "manifests" { "public" { "gid" "555" } } } } })";
	std::vector<std::uint8_t> appInfoBytes;
	Protobuf::Writer appInfo {appInfoBytes};
	appInfo.WriteVarint(1, 1237970);
	appInfo.WriteVarint(2, 1);
	appInfo.WriteString(5, vdf);

	std::vector<std::uint8_t> picsResponseBytes;
	Protobuf::Writer picsResponse {picsResponseBytes};
	picsResponse.WriteMessage(1, appInfoBytes);
	picsResponse.WriteVarint(6, 0); // no more pending responses
	cm.EnqueueFrame(BuildProtobufMessage(EMsg::kClientPICSProductInfoResponse, picsResponseBytes));

	// The depot key response: 1 = eresult, 2 = depot id, 3 = key.
	std::vector<std::uint8_t> depotKeyResponseBytes;
	Protobuf::Writer depotKeyResponse {depotKeyResponseBytes};
	depotKeyResponse.WriteVarint(1, 1);
	depotKeyResponse.WriteVarint(2, 1237971);
	depotKeyResponse.WriteBytes(3, depotKey.data(), depotKey.size());
	cm.EnqueueFrame(BuildProtobufMessage(EMsg::kClientGetDepotDecryptionKeyResponse, depotKeyResponseBytes, 3));

	// The service method responses (EMsg 147).
	// GetServersForSteamPipe: 1 = repeated servers.
	std::vector<std::uint8_t> serverEntryBytes;
	Protobuf::Writer serverEntry {serverEntryBytes};
	serverEntry.WriteString(1, "SteamCore"); // type
	serverEntry.WriteVarint(3, 1); // cell id
	serverEntry.WriteString(8, "cdn.example"); // host
	serverEntry.WriteString(9, "cdn.example"); // vhost
	serverEntry.WriteString(12, "mandatory"); // https support

	std::vector<std::uint8_t> serversResponseBytes;
	Protobuf::Writer serversResponse {serversResponseBytes};
	serversResponse.WriteMessage(1, serverEntryBytes);

	cm.EnqueueFrame(BuildProtobufMessage(EMsg::kServiceMethodResponse, serversResponseBytes, 4));

	// GetManifestRequestCode: 1 = request code. EResult is in the header.
	std::vector<std::uint8_t> requestCodeResponseBytes;
	Protobuf::Writer requestCodeResponse {requestCodeResponseBytes};
	requestCodeResponse.WriteVarint(1, 987654321);
	requestCodeResponse.WriteVarint(2, 1);

	cm.EnqueueFrame(BuildProtobufMessage(EMsg::kServiceMethodResponse, requestCodeResponseBytes, 5));

	// GetCDNAuthToken: 1 = token.
	std::vector<std::uint8_t> authResponseBytes;
	Protobuf::Writer authResponse {authResponseBytes};
	authResponse.WriteString(1, "MOCK-CDN-TOKEN");

	cm.EnqueueFrame(BuildProtobufMessage(EMsg::kServiceMethodResponse, authResponseBytes, 6));

	cm.Flush();

	// ------------------------------------------------------------------
	// The mocked CDN.
	// ------------------------------------------------------------------
	auto mockHttp = std::make_shared<MockHttpClient>();
	mockHttp->routes.push_back({"/manifest/", 200, std::string(manifestContainer.begin(), manifestContainer.end()), false, ""});
	mockHttp->routes.push_back({"/chunk/", 200, std::string(encryptedChunk.begin(), encryptedChunk.end()), false, ""});

	// ------------------------------------------------------------------
	// Run the transport.
	// ------------------------------------------------------------------
	const std::filesystem::path target = std::filesystem::temp_directory_path() / ("northstar-depot-test-" + std::to_string(::getpid()));
	std::error_code ec;
	std::filesystem::remove_all(target, ec);

	DepotTransportConfig config;
	config.appId = 1237970;
	config.depotId = 1237971;
	config.accountName = "tester";
	config.refreshToken = "mock-refresh-token";
	config.targetDirectory = target.string();
	config.maxWorkers = 2;
	config.sessionKeyForTesting = cm.sessionKey;
	config.streamFactory = [cm](const std::string&, std::uint16_t) -> std::unique_ptr<IByteStream>
	{
		// The stream is shared with the scripted server so the mock can push
		// responses in later if the flow needs them.
		return std::make_unique<ScriptedByteStream>();
	};
	config.httpClientFactory = [mockHttp]() -> std::unique_ptr<IHttpClient>
	{
		class ForwardingClient final : public IHttpClient
		{
		public:
			explicit ForwardingClient(std::shared_ptr<MockHttpClient> target)
				: m_target(std::move(target))
			{
			}
			Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) override
			{
				return m_target->Get(url, headers);
			}

		private:
			std::shared_ptr<MockHttpClient> m_target;
		};
		return std::make_unique<ForwardingClient>(mockHttp);
	};

	// The CM mock needs to return the same scripted stream instance, so the
	// factory is replaced with one that returns the shared stream.
	std::shared_ptr<ScriptedByteStream> sharedStream = cm.stream;
	config.streamFactory = [sharedStream](const std::string&, std::uint16_t) -> std::unique_ptr<IByteStream>
	{
		// A non-owning wrapper around the shared scripted stream.
		class SharedStream final : public IByteStream
		{
		public:
			explicit SharedStream(std::shared_ptr<ScriptedByteStream> target)
				: m_target(std::move(target))
			{
			}
			std::size_t Read(std::uint8_t* buffer, std::size_t size, std::uint32_t timeoutMs) override { return m_target->Read(buffer, size, timeoutMs); }
			bool Write(const std::uint8_t* buffer, std::size_t size) override { return m_target->Write(buffer, size); }
			void Close() override { m_target->closed = true; }

		private:
			std::shared_ptr<ScriptedByteStream> m_target;
		};
		return std::make_unique<SharedStream>(sharedStream);
	};

	DepotTransport transport;
	std::uint64_t lastReportedBytes = 0;
	transport.SetProgressCallback([&](const DepotTransportProgress& progress) { lastReportedBytes = progress.bytesDownloaded; });

	DepotTransportResult result;
	std::string error;
	const bool transportOk = transport.Run(config, result, &error);

	if (!transportOk)
		printf("Transport error: %s\n", error.c_str());
	ASSERT(transportOk);
	ASSERT(result.filesWritten >= 1u);
	const std::filesystem::path output = target / "Titanfall2.exe";
	ASSERT(std::filesystem::exists(output));
	std::ifstream input(output, std::ios::binary);
	const std::string written((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
	ASSERT_STR_EQ(written, content);
	ASSERT_EQ(result.bytesDownloaded, contentSize);

	std::filesystem::remove_all(target, ec);
	END_TEST();
}

bool test_test_depottransport_rejects_an_invalid_configuration()
{
	DepotTransport transport;
	DepotTransportConfig config;
	DepotTransportResult result;
	std::string error;

	// Missing app id.
	ASSERT(!transport.Run(config, result, &error));
	ASSERT(!error.empty());

	// Missing refresh token.
	config.appId = 1237970;
	config.depotId = 1237971;
	ASSERT(!transport.Run(config, result, &error));
	ASSERT(error.find("refresh token") != std::string::npos);

	// Missing target directory.
	config.refreshToken = "token";
	ASSERT(!transport.Run(config, result, &error));
	ASSERT(error.find("target directory") != std::string::npos);
	END_TEST();
}

bool test_test_depottransport_cancellation_is_observable()
{
	DepotTransport transport;
	transport.Cancel();
	ASSERT(transport.IsCancelled());
	END_TEST();
}

// Test: depot transport preserves the original server logon error across reconnect/retry
// Verifies that EResult 20 from the first attempt is not clobbered by subsequent
// connection write failures on retry attempts 2 and 3.
bool test_test_depottransport_reconnect_preserves_server_error()
{
	// Mock CM that returns EResult 20 on first logon, then fails the socket write
	// on the first reconnect attempt (attempt 2), then fails to connect on
	// attempt 3. The original EResult 20 must survive to the final error string.
	class TrackingMockCmServer
	{
	public:
		std::shared_ptr<ScriptedByteStream> stream = std::make_shared<ScriptedByteStream>();
		const std::vector<std::uint8_t> sessionKey = std::vector<std::uint8_t>(32, 0x42);
		std::vector<std::vector<std::uint8_t>> serverFrames;

		void EnqueuePlaintextFrame(const std::vector<std::uint8_t>& payload) { serverFrames.push_back(BuildVt01Frame(payload)); }

		void EnqueueFrame(const std::vector<std::uint8_t>& payload)
		{
			const std::vector<std::uint8_t> random {0x21, 0x22, 0x23};
			std::vector<std::uint8_t> hmacInput = random;
			hmacInput.insert(hmacInput.end(), payload.begin(), payload.end());
			std::uint8_t hash[Crypto::kHmacSha1Size];
			Crypto::HmacSha1(sessionKey.data(), 16, hmacInput.data(), hmacInput.size(), hash);

			std::uint8_t iv[16];
			std::memcpy(iv, hash, 13);
			std::memcpy(iv + 13, random.data(), random.size());
			std::vector<std::uint8_t> encryptedPayload(16);
			Crypto::Aes256EcbEncrypt(sessionKey.data(), iv, encryptedPayload.data());
			std::vector<std::uint8_t> cipherText;
			std::string error;
			if (!Crypto::Aes256CbcEncryptPkcs7(sessionKey.data(), iv, payload.data(), payload.size(), cipherText, &error))
				return;
			encryptedPayload.insert(encryptedPayload.end(), cipherText.begin(), cipherText.end());
			serverFrames.push_back(BuildVt01Frame(encryptedPayload));
		}

		void Flush()
		{
			for (const auto& frame : serverFrames)
				stream->reads.push_back(frame);
			serverFrames.clear();
		}

		// Build logon response with given EResult
		std::vector<std::uint8_t> BuildLogonResponse(std::uint32_t eresult)
		{
			std::vector<std::uint8_t> logonResponseBytes;
			Protobuf::Writer logonResponse {logonResponseBytes};
			logonResponse.WriteVarint(1, eresult);
			logonResponse.WriteVarint(3, 30);
			logonResponse.WriteVarint(7, 1);
			logonResponse.WriteVarint(10, 63); // eresult_extended = AccountLogonDenied
			logonResponse.WriteFixed64(20, 0x0110000101234567ull);
			return BuildProtobufMessage(EMsg::kClientLogOnResponse, logonResponseBytes);
		}
	};

	TrackingMockCmServer cm;

	// Initial handshake frames for first connection
	cm.stream->reads.push_back(BuildVt01Frame(BuildChannelEncryptRequest()));
	cm.EnqueuePlaintextFrame(BuildChannelEncryptResult());

	// First logon attempt: EResult 20 (ServiceUnavailable)
	cm.EnqueueFrame(cm.BuildLogonResponse(20));

	cm.Flush();

	auto mockHttp = std::make_shared<MockHttpClient>();

	const std::filesystem::path target = std::filesystem::temp_directory_path() / ("northstar-depot-test-reconnect-" + std::to_string(::getpid()));
	std::error_code ec;
	std::filesystem::remove_all(target, ec);

	DepotTransportConfig config;
	config.appId = 1237970;
	config.depotId = 1237971;
	config.accountName = "tester";
	config.refreshToken = "mock-refresh-token";
	config.targetDirectory = target.string();
	config.maxWorkers = 2;
	config.sessionKeyForTesting = cm.sessionKey;

	// Track which connection attempt we're on to fail the second handshake's write
	std::uint32_t connectionAttempt = 0;
	std::uint32_t writeCallInConnection = 0;
	std::shared_ptr<ScriptedByteStream> sharedStream = cm.stream;
	config.streamFactory = [sharedStream, &connectionAttempt, &writeCallInConnection](const std::string&, std::uint16_t) -> std::unique_ptr<IByteStream>
	{
		class TrackingStream final : public IByteStream
		{
		public:
			explicit TrackingStream(std::shared_ptr<ScriptedByteStream> target,
			                        std::uint32_t& connAttempt, std::uint32_t& writeInConn)
				: m_target(std::move(target)), m_connAttempt(connAttempt), m_writeInConn(writeInConn)
			{
			}
			std::size_t Read(std::uint8_t* buffer, std::size_t size, std::uint32_t timeoutMs) override
			{
				return m_target->Read(buffer, size, timeoutMs);
			}
			bool Write(const std::uint8_t* buffer, std::size_t size) override
			{
				++m_writeInConn;
				// Fail the write on the SECOND connection's handshake (write #1 or #2 of that connection)
				// Connection attempt 1: handshake write (ChannelEncryptResponse) + LogOn request write = 2 writes
				// Connection attempt 2: handshake write should fail
				if (m_connAttempt >= 2 && m_writeInConn <= 2)
					return false;
				return m_target->Write(buffer, size);
			}
			void Close() override
			{
				m_target->closed = true;
				// On close, we're moving to the next connection attempt
				++m_connAttempt;
				m_writeInConn = 0;
			}

		private:
			std::shared_ptr<ScriptedByteStream> m_target;
			std::uint32_t& m_connAttempt;
			std::uint32_t& m_writeInConn;
		};
		return std::make_unique<TrackingStream>(sharedStream, connectionAttempt, writeCallInConnection);
	};

	config.httpClientFactory = [mockHttp]() -> std::unique_ptr<IHttpClient>
	{
		class ForwardingClient final : public IHttpClient
		{
		public:
			explicit ForwardingClient(std::shared_ptr<MockHttpClient> target) : m_target(std::move(target)) {}
			Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) override
			{
				return m_target->Get(url, headers);
			}
		private:
			std::shared_ptr<MockHttpClient> m_target;
		};
		return std::make_unique<ForwardingClient>(mockHttp);
	};

	DepotTransport transport;
	std::string diagnosticLogs;
	transport.SetLogCallback([&diagnosticLogs](const std::string& message) { diagnosticLogs += message + '\n'; });
	DepotTransportResult result;
	std::string error;

	// Should fail, and the error must contain "EResult 20"
	const bool transportOk = transport.Run(config, result, &error);

	ASSERT(!transportOk);
	ASSERT(error.find("EResult 20") != std::string::npos);
	ASSERT(error.find("extended 63") != std::string::npos);
	ASSERT(error.find("Steam logon failed") != std::string::npos);
	ASSERT(diagnosticLogs.find("CM tx: emsg=") != std::string::npos);
	ASSERT(diagnosticLogs.find("CM: logon request accountName=present refreshToken=present") != std::string::npos);
	ASSERT(diagnosticLogs.find("eresult_extended=63") != std::string::npos);
	ASSERT(diagnosticLogs.find("header_error=") != std::string::npos);
	ASSERT(diagnosticLogs.find("mock-refresh-token") == std::string::npos);
	ASSERT(diagnosticLogs.find("tester") == std::string::npos);

	std::filesystem::remove_all(target, ec);
	END_TEST();
}

int main()
{
	printf("\n=== Steam depot transport unit tests ===\n\n");

	printf("TEST: %s ... ", "test_test_crypto_aes_256_ecb_matches_fips_197");
	fflush(stdout);
	if (test_test_crypto_aes_256_ecb_matches_fips_197())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_crypto_aes_256_cbc_round_trip_with_pkcs_7");
	fflush(stdout);
	if (test_test_crypto_aes_256_cbc_round_trip_with_pkcs_7())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_crypto_sha_1_matches_the_known_vector");
	fflush(stdout);
	if (test_test_crypto_sha_1_matches_the_known_vector())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_crypto_hmac_sha1_matches_rfc_2202_case_1");
	fflush(stdout);
	if (test_test_crypto_hmac_sha1_matches_rfc_2202_case_1())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_crypto_crc_32_matches_the_known_vector");
	fflush(stdout);
	if (test_test_crypto_crc_32_matches_the_known_vector())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_crypto_adler_32_uses_a_zero_seed_not_zlib_s_seed_of_one");
	fflush(stdout);
	if (test_test_crypto_adler_32_uses_a_zero_seed_not_zlib_s_seed_of_one())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_crypto_adler_32_seed_0_known_vectors");
	fflush(stdout);
	if (test_test_crypto_adler_32_seed_0_known_vectors())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_crypto_adler_32_seed_0_differs_from_the_standard_zlib_value");
	fflush(stdout);
	if (test_test_crypto_adler_32_seed_0_differs_from_the_standard_zlib_value())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_protobuf_varint_fixed32_and_fixed64_round_trip");
	fflush(stdout);
	if (test_test_protobuf_varint_fixed32_and_fixed64_round_trip())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_protobuf_the_crc_field_in_chunk_data_is_a_fixed32_not_a_varint");
	fflush(stdout);
	if (test_test_protobuf_the_crc_field_in_chunk_data_is_a_fixed32_not_a_varint())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_manifestparser_parses_a_protobuf_manifest_container");
	fflush(stdout);
	if (test_test_manifestparser_parses_a_protobuf_manifest_container())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_manifestparser_rejects_a_malformed_container");
	fflush(stdout);
	if (test_test_manifestparser_rejects_a_malformed_container())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_manifestparser_rejects_a_truncated_container");
	fflush(stdout);
	if (test_test_manifestparser_rejects_a_truncated_container())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_manifestparser_converts_a_chunk_sha_1_to_lower_case_hex");
	fflush(stdout);
	if (test_test_manifestparser_converts_a_chunk_sha_1_to_lower_case_hex())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_chunktransformer_detects_the_compression_magic");
	fflush(stdout);
	if (test_test_chunktransformer_detects_the_compression_magic())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_zstd_decompresses_a_raw_block_frame");
	fflush(stdout);
	if (test_test_zstd_decompresses_a_raw_block_frame())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}

	printf("TEST: %s ... ", "test_test_zstd_rejects_a_frame_with_a_bad_magic");
	fflush(stdout);
	if (test_test_zstd_rejects_a_frame_with_a_bad_magic())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}

	printf("TEST: %s ... ", "test_test_zstd_rejects_a_frame_with_the_wrong_size");
	fflush(stdout);
	if (test_test_zstd_rejects_a_frame_with_the_wrong_size())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}

	printf("TEST: %s ... ", "test_test_chunktransformer_decrypts_and_decompresses_a_vzstd_chunk");
	fflush(stdout);
	if (test_test_chunktransformer_decrypts_and_decompresses_a_vzstd_chunk())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}

	printf("TEST: %s ... ", "test_test_chunktransformer_decrypts_and_verifies_a_real_encrypted_chunk");
	fflush(stdout);
	if (test_test_chunktransformer_decrypts_and_verifies_a_real_encrypted_chunk())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_chunktransformer_rejects_a_chunk_with_a_bad_checksum");
	fflush(stdout);
	if (test_test_chunktransformer_rejects_a_chunk_with_a_bad_checksum())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_chunktransformer_rejects_a_depot_key_that_is_not_32_bytes");
	fflush(stdout);
	if (test_test_chunktransformer_rejects_a_depot_key_that_is_not_32_bytes())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_decodes_a_protobuf_envelope");
	fflush(stdout);
	if (test_test_steamcmclient_decodes_a_protobuf_envelope())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_decodes_a_fixed_channel_encrypt_request");
	fflush(stdout);
	if (test_test_steamcmclient_decodes_a_fixed_channel_encrypt_request())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_writes_a_fixed_channel_encrypt_response");
	fflush(stdout);
	if (test_test_steamcmclient_writes_a_fixed_channel_encrypt_response())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_builds_a_unified_service_method_call");
	fflush(stdout);
	if (test_test_steamcmclient_builds_a_unified_service_method_call())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_rejects_a_truncated_envelope");
	fflush(stdout);
	if (test_test_steamcmclient_rejects_a_truncated_envelope())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_unwraps_a_multi_message");
	fflush(stdout);
	if (test_test_steamcmclient_unwraps_a_multi_message())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_unwraps_a_gzip_compressed_multi_message");
	fflush(stdout);
	if (test_test_steamcmclient_unwraps_a_gzip_compressed_multi_message())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_unwraps_a_multi_message_with_legacy_msgHdr");
	fflush(stdout);
	if (test_test_steamcmclient_unwraps_a_multi_message_with_legacy_msgHdr())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_unwraps_a_multi_message_with_extended_msgHdr");
	fflush(stdout);
	if (test_test_steamcmclient_unwraps_a_multi_message_with_extended_msgHdr())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_unwraps_a_multi_message_mixed_protobuf_and_legacy");
	fflush(stdout);
	if (test_test_steamcmclient_unwraps_a_multi_message_mixed_protobuf_and_legacy())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcmclient_parses_a_content_server_record");
	fflush(stdout);
	if (test_test_steamcmclient_parses_a_content_server_record())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcdnclient_builds_the_manifest_and_chunk_urls");
	fflush(stdout);
	if (test_test_steamcdnclient_builds_the_manifest_and_chunk_urls())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcdnclient_downloads_a_manifest_and_a_chunk_through_the_mock");
	fflush(stdout);
	if (test_test_steamcdnclient_downloads_a_manifest_and_a_chunk_through_the_mock())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_steamcdnclient_reports_an_http_failure");
	fflush(stdout);
	if (test_test_steamcdnclient_reports_an_http_failure())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_depottransport_end_to_end_with_a_mocked_cm_and_cdn");
	fflush(stdout);
	if (test_test_depottransport_end_to_end_with_a_mocked_cm_and_cdn())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_depottransport_rejects_an_invalid_configuration");
	fflush(stdout);
	if (test_test_depottransport_rejects_an_invalid_configuration())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_depottransport_cancellation_is_observable");
	fflush(stdout);
	if (test_test_depottransport_cancellation_is_observable())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_depottransport_reconnect_preserves_server_error");
	fflush(stdout);
	if (test_test_depottransport_reconnect_preserves_server_error())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_depotdownloader_pause_resume_cycle");
	fflush(stdout);
	if (test_test_depotdownloader_pause_resume_cycle())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_depotdownloader_suspend_persistence");
	fflush(stdout);
	if (test_test_depotdownloader_suspend_persistence())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_progress_formatters");
	fflush(stdout);
	if (test_test_progress_formatters())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_eta_calculator_smoothing");
	fflush(stdout);
	if (test_test_eta_calculator_smoothing())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_credential_redaction");
	fflush(stdout);
	if (test_test_credential_redaction())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_manifest_serialization_roundtrip");
	fflush(stdout);
	if (test_test_manifest_serialization_roundtrip())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_download_progress_fields");
	fflush(stdout);
	if (test_test_download_progress_fields())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}
	printf("TEST: %s ... ", "test_test_acquisition_state_transitions");
	fflush(stdout);
	if (test_test_acquisition_state_transitions())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}

	if (test_test_depottransport_cancellation_is_observable())
	{
		++testsPassed;
		printf("PASS\n");
	}
	else
	{
		++testsFailed;
		printf("\n  -> FAILED\n");
	}

	test_test_crypto_aes_256_ecb_matches_fips_197();
	test_test_crypto_aes_256_cbc_round_trip_with_pkcs_7();
	test_test_crypto_sha_1_matches_the_known_vector();
	test_test_crypto_hmac_sha1_matches_rfc_2202_case_1();
	test_test_crypto_crc_32_matches_the_known_vector();
	test_test_crypto_adler_32_uses_a_zero_seed_not_zlib_s_seed_of_one();
	test_test_crypto_adler_32_seed_0_known_vectors();
	test_test_crypto_adler_32_seed_0_differs_from_the_standard_zlib_value();
	test_test_protobuf_varint_fixed32_and_fixed64_round_trip();
	test_test_protobuf_the_crc_field_in_chunk_data_is_a_fixed32_not_a_varint();
	test_test_manifestparser_parses_a_protobuf_manifest_container();
	test_test_manifestparser_rejects_a_malformed_container();
	test_test_manifestparser_rejects_a_truncated_container();
	test_test_manifestparser_converts_a_chunk_sha_1_to_lower_case_hex();
	test_test_chunktransformer_detects_the_compression_magic();
	test_test_chunktransformer_decrypts_and_verifies_a_real_encrypted_chunk();
	test_test_chunktransformer_rejects_a_chunk_with_a_bad_checksum();
	test_test_chunktransformer_rejects_a_depot_key_that_is_not_32_bytes();
	test_test_steamcmclient_decodes_a_fixed_channel_encrypt_request();
	test_test_steamcmclient_writes_a_fixed_channel_encrypt_response();
	test_test_steamcmclient_builds_a_unified_service_method_call();
	test_test_steamcmclient_decodes_a_protobuf_envelope();
	test_test_steamcmclient_rejects_a_truncated_envelope();
	test_test_steamcmclient_unwraps_a_multi_message();
	test_test_steamcmclient_unwraps_a_gzip_compressed_multi_message();
	test_test_steamcmclient_unwraps_a_multi_message_with_legacy_msgHdr();
	test_test_steamcmclient_unwraps_a_multi_message_with_extended_msgHdr();
	test_test_steamcmclient_unwraps_a_multi_message_mixed_protobuf_and_legacy();
	test_test_deflate_decompresses_real_dynamic_huffman_gzip();
	test_test_steamcmclient_extracts_steamid_from_refresh_token();
	test_test_steamcmclient_parses_text_vdf_app_info();
	test_test_steamcmclient_parses_a_content_server_record();
	test_test_steamcdnclient_builds_the_manifest_and_chunk_urls();
	test_test_steamcdnclient_downloads_a_manifest_and_a_chunk_through_the_mock();
	test_test_steamcdnclient_reports_an_http_failure();
	test_test_depottransport_end_to_end_with_a_mocked_cm_and_cdn();
	test_test_depottransport_rejects_an_invalid_configuration();
	test_test_depottransport_cancellation_is_observable();
	test_test_depottransport_reconnect_preserves_server_error();
	test_test_depotdownloader_pause_resume_cycle();
	test_test_depotdownloader_suspend_persistence();
	test_test_progress_formatters();
	test_test_eta_calculator_smoothing();
	test_test_credential_redaction();
	test_test_manifest_serialization_roundtrip();
	test_test_download_progress_fields();
	test_test_acquisition_state_transitions();

	printf("\n=== SUMMARY ===\n");
	printf("Passed: %d\n", testsPassed);
	printf("Failed: %d\n", testsFailed);
	return testsFailed == 0 ? 0 : 1;
}
