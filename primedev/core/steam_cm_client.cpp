#include "steam_cm_client.h"
#include <array>

#include "steam_crypto.h"
#include "steam_deflate.h"
#include "steam_protobuf.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <future>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

namespace NS::Steam
{
	namespace
	{
		inline constexpr std::uint32_t kVt01Magic = 0x31305456u; // "VT01"
		inline constexpr std::uint32_t kProtoVersion = 65580u; // matches SteamKit/ValvePython/Greenhouse reference
		inline constexpr std::uint32_t kUniversePublic = 1u;
		inline constexpr std::uint32_t kClientOsTypeWindows = 20u; // k_EClientOSTypeWindows
		inline constexpr std::uint32_t kMaxFrameSize = 16u * 1024u * 1024u;
		inline constexpr std::size_t kMaxMultiUncompressedBytes = 64U * 1024U * 1024U;
		inline constexpr std::uint64_t kAnonSteamId = (1ull << 56) | (10ull << 52); // AnonUser/Public universe

		// Steam's public RSA key (universe 1) in SubjectPublicKeyInfo DER form.
		// This is the well-known Steam network key used for the CM channel
		// encryption handshake; it is a public key and carries no secrets.
		const std::uint8_t kSteamPublicKeyDer[] = {
			0x30, 0x81, 0x9D, 0x30, 0x0D, 0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01,
			0x05, 0x00, 0x03, 0x81, 0x8B, 0x00, 0x30, 0x81, 0x87, 0x02, 0x81, 0x81, 0x00, 0xDF, 0xEC, 0x1A,
			0xD6, 0x2C, 0x10, 0x66, 0x2C, 0x17, 0x35, 0x3A, 0x14, 0xB0, 0x7C, 0x59, 0x11, 0x7F, 0x9D, 0xD3,
			0xD8, 0x2B, 0x7A, 0xE3, 0xE0, 0x15, 0xCD, 0x19, 0x1E, 0x46, 0xE8, 0x7B, 0x87, 0x74, 0xA2, 0x18,
			0x46, 0x31, 0xA9, 0x03, 0x14, 0x79, 0x82, 0x8E, 0xE9, 0x45, 0xA2, 0x49, 0x12, 0xA9, 0x23, 0x68,
			0x73, 0x89, 0xCF, 0x69, 0xA1, 0xB1, 0x61, 0x46, 0xBD, 0xC1, 0xBE, 0xBF, 0xD6, 0x01, 0x1B, 0xD8,
			0x81, 0xD4, 0xDC, 0x90, 0xFB, 0xFE, 0x4F, 0x52, 0x73, 0x66, 0xCB, 0x95, 0x70, 0xD7, 0xC5, 0x8E,
			0xBA, 0x1C, 0x7A, 0x33, 0x75, 0xA1, 0x62, 0x34, 0x46, 0xBB, 0x60, 0xB7, 0x80, 0x68, 0xFA, 0x13,
			0xA7, 0x7A, 0x8A, 0x37, 0x4B, 0x9E, 0xC6, 0xF4, 0x5D, 0x5F, 0x3A, 0x99, 0xF9, 0x9E, 0xC4, 0x3A,
			0xE9, 0x63, 0xA2, 0xBB, 0x88, 0x19, 0x28, 0xE0, 0xE7, 0x14, 0xC0, 0x42, 0x89, 0x02, 0x01, 0x11};

		void AppendUint32(std::vector<std::uint8_t>& output, std::uint32_t value)
		{
			output.push_back(static_cast<std::uint8_t>(value & 0xffu));
			output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffu));
			output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffu));
			output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffu));
		}

		std::uint32_t ReadUint32(const std::uint8_t* data)
		{
			return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U) |
				   (static_cast<std::uint32_t>(data[2]) << 16U) | (static_cast<std::uint32_t>(data[3]) << 24U);
		}


		std::uint16_t ReadUint16(const std::uint8_t* data)
		{
			return static_cast<std::uint16_t>(data[0]) | (static_cast<std::uint16_t>(data[1]) << 8U);
		}

		std::uint64_t ReadUint64(const std::uint8_t* data)
		{
			std::uint64_t value = 0;
			for (std::size_t index = 0; index < 8; ++index)
				value |= static_cast<std::uint64_t>(data[index]) << (index * 8U);
			return value;
		}

		void AppendUint64(std::vector<std::uint8_t>& output, std::uint64_t value)
		{
			for (std::size_t index = 0; index < 8; ++index)
				output.push_back(static_cast<std::uint8_t>((value >> (index * 8U)) & 0xffu));
		}

		// ------------------------------------------------------------------
		// Session encryption (NetFilterEncryptionWithHMAC).
		//
		// The IV is HMAC-SHA1(random[3] + plaintext)[0..12] + random[3]; it is
		// AES-256-ECB encrypted and prepended to the AES-256-CBC payload.
		// ------------------------------------------------------------------
		class SessionCipher
		{
		public:
			bool Initialise(const std::uint8_t sessionKey[32])
			{
				std::memcpy(m_key.data(), sessionKey, 32);
				// The HMAC secret is the first 16 bytes of the session key.
				std::memcpy(m_hmacSecret.data(), sessionKey, 16);
				return true;
			}

			bool Encrypt(const std::uint8_t* input, std::size_t size, std::vector<std::uint8_t>& output, std::string* error) const
			{
				const std::vector<std::uint8_t> random = Crypto::RandomBytes(3);
				std::uint8_t iv[16];
				BuildIv(random.data(), input, size, iv);

				std::vector<std::uint8_t> encryptedIv(16);
				if (!Crypto::Aes256EcbEncrypt(m_key.data(), iv, encryptedIv.data()))
				{
					if (error)
						*error = "Failed to encrypt session IV";
					return false;
				}

				std::vector<std::uint8_t> cipherText;
				if (!Crypto::Aes256CbcEncryptPkcs7(m_key.data(), iv, input, size, cipherText, error))
					return false;

				output.clear();
				output.reserve(encryptedIv.size() + cipherText.size());
				output.insert(output.end(), encryptedIv.begin(), encryptedIv.end());
				output.insert(output.end(), cipherText.begin(), cipherText.end());
				return true;
			}

			bool Decrypt(const std::uint8_t* input, std::size_t size, std::vector<std::uint8_t>& output, std::string* error) const
			{
				if (size < 16)
				{
					if (error)
						*error = "Encrypted payload is shorter than the IV";
					return false;
				}

				std::uint8_t iv[16];
				if (!Crypto::Aes256EcbDecrypt(m_key.data(), input, iv))
				{
					if (error)
						*error = "Failed to decrypt session IV";
					return false;
				}

				std::vector<std::uint8_t> plainText;
				if (!Crypto::Aes256CbcDecryptPkcs7(m_key.data(), iv, input + 16, size - 16, plainText, error))
					return false;

				// Verify the HMAC portion of the IV.
				const std::vector<std::uint8_t> random(iv + 13, iv + 16);
				std::uint8_t expected[16];
				BuildIv(random.data(), plainText.data(), plainText.size(), expected);
				if (!Crypto::ConstantTimeEquals(expected, iv, 13))
				{
					if (error)
						*error = "Session HMAC validation failed";
					return false;
				}

				output = std::move(plainText);
				return true;
			}

		private:
			void BuildIv(const std::uint8_t* random, const std::uint8_t* plainText, std::size_t plainTextSize, std::uint8_t iv[16]) const
			{
				std::vector<std::uint8_t> hmacInput;
				hmacInput.reserve(3 + plainTextSize);
				hmacInput.insert(hmacInput.end(), random, random + 3);
				if (plainTextSize > 0 && plainText != nullptr)
					hmacInput.insert(hmacInput.end(), plainText, plainText + plainTextSize);

				std::uint8_t hash[Crypto::kHmacSha1Size];
				Crypto::HmacSha1(m_hmacSecret.data(), m_hmacSecret.size(), hmacInput.data(), hmacInput.size(), hash);

				std::memcpy(iv, hash, 13);
				std::memcpy(iv + 13, random, 3);
			}

			std::array<std::uint8_t, 32> m_key {};
			std::array<std::uint8_t, 16> m_hmacSecret {};
		};

	std::vector<std::uint8_t> DecodeBase64Url(std::string_view input)
	{
		std::vector<std::uint8_t> output;
		std::uint32_t value = 0;
		int bits = -8;
		auto decode = [](char character) -> int
		{
			if (character >= 'A' && character <= 'Z') return character - 'A';
			if (character >= 'a' && character <= 'z') return character - 'a' + 26;
			if (character >= '0' && character <= '9') return character - '0' + 52;
			if (character == '-' || character == '+') return 62;
			if (character == '_' || character == '/') return 63;
			return -1;
		};
		for (const char character : input)
		{
			if (character == '=')
				break;
			const int digit = decode(character);
			if (digit < 0)
				return {};
			value = (value << 6U) | static_cast<std::uint32_t>(digit);
			bits += 6;
			if (bits >= 0)
			{
				output.push_back(static_cast<std::uint8_t>((value >> bits) & 0xffU));
				bits -= 8;
			}
		}
		return output;
	}

	} // namespace

	// ----------------------------------------------------------------------
	// SteamCmClient::Impl
	// ----------------------------------------------------------------------
	struct SteamCmClient::Impl
	{
		CmClientConfig config;
		std::unique_ptr<IByteStream> stream;
		SessionCipher cipher;
		bool encrypted = false;
		bool loggedOn = false;
		std::uint64_t nextJobId = 1;
		std::mutex sendMutex;
		std::mutex receiveMutex;
		std::deque<SteamEnvelope> pending;

		bool WriteFrame(const std::vector<std::uint8_t>& payload, std::string* error)
		{
			std::lock_guard<std::mutex> lock(sendMutex);
			const std::uint32_t msgType = payload.size() >= 4 ? (ReadUint32(payload.data()) & 0x7fffffffu) : 0;
			if (!stream)
			{
				if (error)
					*error = "Steam CM connection is not open";
				return false;
			}

			std::vector<std::uint8_t> wire;
			wire.reserve(payload.size() + 8 + (encrypted ? 16 : 0));
			std::vector<std::uint8_t> wirePayload;

			if (encrypted)
			{
				std::vector<std::uint8_t> encryptedPayload;
				if (!cipher.Encrypt(payload.data(), payload.size(), encryptedPayload, error))
					return false;
				wirePayload = std::move(encryptedPayload);
			}
			else
			{
				wirePayload = payload;
			}

			AppendUint32(wire, static_cast<std::uint32_t>(wirePayload.size()));
			AppendUint32(wire, kVt01Magic);
			wire.insert(wire.end(), wirePayload.begin(), wirePayload.end());

			if (!stream->Write(wire.data(), wire.size()))
			{
				if (config.log)
					config.log(
						"CM tx: emsg=" + std::to_string(msgType) + " payload=" + std::to_string(payload.size()) +
						" wire=" + std::to_string(wire.size()) + " encrypted=" + std::to_string(encrypted ? 1 : 0) + " write=0");
				if (error)
					*error = "Failed to write to the Steam CM connection";
				return false;
			}
			const bool flushed = stream->Flush();
			if (config.log)
				config.log(
					"CM tx: emsg=" + std::to_string(msgType) + " payload=" + std::to_string(payload.size()) +
					" wire=" + std::to_string(wire.size()) + " encrypted=" + std::to_string(encrypted ? 1 : 0) +
					" write=1 flush=" + std::to_string(flushed ? 1 : 0));
			if (!flushed && error)
				*error = "Failed to flush the Steam CM connection";
			return flushed;
		}

		// Reads a single VT01 frame from the socket.
		bool ReadFrame(std::vector<std::uint8_t>& payload, std::string* error)
		{
			if (!stream)
			{
				if (error)
					*error = "Steam CM connection is not open";
				return false;
			}

			std::uint8_t header[8];
			if (!ReadExact(header, 8, error))
				return false;

			const std::uint32_t length = ReadUint32(header);
			const std::uint32_t magic = ReadUint32(header + 4);
			if (magic != kVt01Magic)
			{
				if (error)
					*error = "Invalid Steam CM frame magic";
				return false;
			}
			if (length == 0 || length > kMaxFrameSize)
			{
				if (error)
					*error = "Invalid Steam CM frame length";
				return false;
			}

			payload.resize(length);
			if (!ReadExact(payload.data(), payload.size(), error))
				return false;

			if (encrypted)
			{
				std::vector<std::uint8_t> plainText;
				if (!cipher.Decrypt(payload.data(), payload.size(), plainText, error))
					return false;
				payload = std::move(plainText);
			}
			return true;
		}

		bool ReadExact(std::uint8_t* buffer, std::size_t size, std::string* error)
		{
			std::size_t offset = 0;
			const std::uint32_t readTimeoutMs = config.timeoutMs; // 0 = blocking; default 30s per read chunk
			while (offset < size)
			{
				const std::size_t read = stream->Read(buffer + offset, size - offset, readTimeoutMs);
				if (read == 0)
				{
					if (config.log)
						config.log(
							"CM read: closed_or_timeout requested=" + std::to_string(size) +
							" received=" + std::to_string(offset) + " remaining=" + std::to_string(size - offset) +
							" timeoutMs=" + std::to_string(readTimeoutMs));
					if (error)
						*error = "Steam CM connection closed or timed out while reading";
					return false;
				}
				offset += read;
			}
			return true;
		}

		// Reads frames until a message matching the predicate arrives.
		bool WaitForMessage(
			std::uint32_t expectedMsgType, std::uint64_t expectedJobId, bool matchJobId, SteamEnvelope& result, std::string* error)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(config.timeoutMs);
			while (true)
			{
				// Drain anything already queued.
				while (!pending.empty())
				{
					SteamEnvelope candidate = pending.front();
					pending.pop_front();
					if (candidate.msgType != expectedMsgType)
						continue;
					if (matchJobId && candidate.jobIdTarget != expectedJobId)
						continue;
					result = std::move(candidate);
					return true;
				}

				if (std::chrono::steady_clock::now() > deadline)
				{
					if (config.log)
						config.log(
							"CM wait: timeout expectedEmsg=" + std::to_string(expectedMsgType) +
							" matchJobId=" + std::to_string(matchJobId ? 1 : 0) + " pending=" + std::to_string(pending.size()));
					if (error)
						*error = "Timed out waiting for a Steam CM response";
					return false;
				}

				std::vector<std::uint8_t> payload;
				if (!ReadFrame(payload, error))
					return false;

				std::vector<SteamEnvelope> messages;
				std::string decodeError;
				const bool isMulti = payload.size() >= 4 && (ReadUint32(payload.data()) & 0x7fffffffu) == EMsg::kMulti;
				if (!SteamCmClient::DecodeMulti(payload.data(), payload.size(), messages, &decodeError))
				{
					if (isMulti)
					{
						if (config.log)
							config.log("CM: Multi decode failed: " + decodeError);
						if (error)
							*error = "Failed to decode Steam Multi message: " + decodeError;
						return false;
					}
					// Not a Multi message: decode it directly.
					SteamEnvelope envelope;
					if (!SteamCmClient::DecodeEnvelope(payload.data(), payload.size(), envelope, &decodeError))
					{
						if (error)
							*error = "Failed to decode Steam CM message: " + decodeError;
						return false;
					}
					messages.push_back(std::move(envelope));
				}

				for (SteamEnvelope& message : messages)
				{
					if (config.log)
						config.log(
							"CM rx: emsg=" + std::to_string(message.msgType) + " body=" + std::to_string(message.body.size()) +
							" jobSource=" + std::to_string(message.jobIdSource) + " jobTarget=" + std::to_string(message.jobIdTarget) +
							" header_eresult=" + std::to_string(message.eResult) +
							" header_error=" + (message.errorMessage.empty() ? "absent" : "present") +
							" steamId=" + (message.steamId != 0 ? "present" : "absent") +
							" sessionId=" + (message.clientSessionId != 0 ? "present" : "absent"));
					if (message.msgType == expectedMsgType && (!matchJobId || message.jobIdTarget == expectedJobId))
					{
						result = std::move(message);
						return true;
					}
					pending.push_back(std::move(message));
				}
			}
		}

		// Builds a protobuf-framed client message.
		// The 0x80000000 flag indicates a protobuf-framed message (post-handshake).
		std::vector<std::uint8_t> BuildMessage(
			std::uint32_t msgType,
			const std::vector<std::uint8_t>& body,
			std::uint64_t jobIdSource = 0xFFFFFFFFFFFFFFFFull,
			std::uint64_t jobIdTarget = 0xFFFFFFFFFFFFFFFFull)
		{
			std::vector<std::uint8_t> header;
			Protobuf::Writer headerWriter(header);
			if (m_steamId != 0)
				headerWriter.WriteFixed64(1, m_steamId);
			if (m_clientSessionId != 0)
				headerWriter.WriteVarint(2, m_clientSessionId);
			if (m_routingAppId != 0)
				headerWriter.WriteVarint(3, m_routingAppId);
			if (jobIdSource != 0xFFFFFFFFFFFFFFFFull)
				headerWriter.WriteFixed64(10, jobIdSource);
			if (jobIdTarget != 0xFFFFFFFFFFFFFFFFull)
				headerWriter.WriteFixed64(11, jobIdTarget);

			std::vector<std::uint8_t> message;
			// Set protobuf flag (0x80000000) on message type for post-handshake messages
			AppendUint32(message, msgType | 0x80000000u);
			AppendUint32(message, static_cast<std::uint32_t>(header.size()));
			message.insert(message.end(), header.begin(), header.end());
			message.insert(message.end(), body.begin(), body.end());
			return message;
		}

		std::uint64_t m_steamId = 0;
		std::uint32_t m_clientSessionId = 0;
		std::uint32_t m_routingAppId = 0;
		std::uint32_t m_heartbeatIntervalMs = 0;
	};

	SteamCmClient::SteamCmClient()
		: m_impl(std::make_unique<Impl>())
	{
	}

	SteamCmClient::~SteamCmClient()
	{
		Disconnect();
	}

	bool SteamCmClient::IsConnected() const
	{
		return m_impl && m_impl->stream != nullptr;
	}

	void SteamCmClient::Disconnect()
	{
		if (!m_impl)
			return;
		if (m_impl->stream)
		{
			m_impl->stream->Close();
			m_impl->stream.reset();
		}
		m_impl->encrypted = false;
		m_impl->loggedOn = false;
		m_impl->pending.clear();
		m_steamId = 0;
		m_clientSessionId = 0;
		m_heartbeatIntervalMs = 0;
	}

	std::uint64_t SteamCmClient::SteamIdFromRefreshToken(const std::string& refreshToken)
	{
		const std::size_t firstDot = refreshToken.find('.');
		const std::size_t secondDot = firstDot == std::string::npos ? std::string::npos : refreshToken.find('.', firstDot + 1);
		if (firstDot == std::string::npos || secondDot == std::string::npos)
			return 0;
		const std::vector<std::uint8_t> payloadBytes =
			DecodeBase64Url(std::string_view(refreshToken).substr(firstDot + 1, secondDot - firstDot - 1));
		const std::string payload(payloadBytes.begin(), payloadBytes.end());
		const std::size_t key = payload.find("\"sub\"");
		if (key == std::string::npos)
			return 0;
		const std::size_t colon = payload.find(':', key + 5);
		if (colon == std::string::npos)
			return 0;
		const std::size_t firstQuote = payload.find('"', colon + 1);
		const std::size_t secondQuote = firstQuote == std::string::npos ? std::string::npos : payload.find('"', firstQuote + 1);
		if (firstQuote == std::string::npos || secondQuote == std::string::npos)
			return 0;
		const std::string id = payload.substr(firstQuote + 1, secondQuote - firstQuote - 1);
		if (id.empty() || id.size() > 20 || !std::all_of(id.begin(), id.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; }))
			return 0;
		try
		{
			return std::stoull(id);
		}
		catch (...)
		{
			return 0;
		}
	}

	bool SteamCmClient::Connect(const CmClientConfig& config, std::string* error)
	{
		Disconnect();
		m_impl->config = config;
		if (m_impl->config.log)
			m_impl->config.log(
				"CM: connect port=" + std::to_string(m_impl->config.port) +
				" timeoutMs=" + std::to_string(m_impl->config.timeoutMs) +
				" customStream=" + std::to_string(m_impl->config.streamFactory ? 1 : 0));
		const std::uint64_t tokenSteamId = SteamIdFromRefreshToken(config.refreshToken);
		m_impl->m_steamId = config.steamId != 0 ? config.steamId : (tokenSteamId != 0 ? tokenSteamId : kAnonSteamId);
		if (m_impl->config.log)
			m_impl->config.log(
				"CM: initial accountType=" + std::to_string((m_impl->m_steamId >> 52U) & 0x0fU) +
				" tokenSteamId=" + (tokenSteamId != 0 ? "present" : "absent"));
		m_impl->m_clientSessionId = 0;
		m_impl->m_routingAppId = 0;

		std::unique_ptr<IByteStream> stream;
		if (m_impl->config.streamFactory)
		{
			stream = m_impl->config.streamFactory(m_impl->config.host, m_impl->config.port);
		}
		else
		{
			stream = CreatePlatformByteStream(m_impl->config.host, m_impl->config.port, error, m_impl->config.log);
		}
		if (!stream)
		{
			if (m_impl->config.log)
				m_impl->config.log("CM: socket connect failed");
			if (error && error->empty())
				*error = "Failed to open the Steam CM connection";
			return false;
		}
		m_impl->stream = std::move(stream);
		if (m_impl->config.log)
			m_impl->config.log("CM: socket connected");

		// The CM immediately sends a ChannelEncryptRequest. Read it, answer
		// with an RSA-OAEP encrypted session key and wait for the result.
		std::vector<std::uint8_t> payload;
		if (!m_impl->ReadFrame(payload, error))
			return false;

		SteamEnvelope request;
		std::string decodeError;
		if (!DecodeEnvelope(payload.data(), payload.size(), request, &decodeError))
		{
			if (error)
				*error = "Failed to decode the CM encryption request: " + decodeError;
			return false;
		}
		if (request.msgType != EMsg::kChannelEncryptRequest)
		{
			if (error)
				*error = "Unexpected first message from the Steam CM";
			return false;
		}

		// The request body uses the fixed CM channel layout, not protobuf:
		// [uint32 protocol][uint32 universe][byte challenge[16]].
		if (request.body.size() < 24)
		{
			if (error)
				*error = "Malformed CM encryption request";
			return false;
		}

		const std::uint32_t protocol = ReadUint32(request.body.data());
		const std::uint32_t universe = ReadUint32(request.body.data() + 4);
		if (m_impl->config.log)
			m_impl->config.log(
				"CM: encryption request protocol=" + std::to_string(protocol) +
				" universe=" + std::to_string(universe) + " body=" + std::to_string(request.body.size()));
		const std::vector<std::uint8_t> challenge(request.body.begin() + 8, request.body.begin() + 24);
		(void)protocol;
		(void)universe;

		// Generate a session key and encrypt (key || challenge) with the
		// Steam RSA public key using OAEP-SHA1.
		const std::vector<std::uint8_t> sessionKey =
			m_impl->config.sessionKeyForTesting.empty() ? Crypto::RandomBytes(32) : m_impl->config.sessionKeyForTesting;
		if (sessionKey.size() != 32)
		{
			if (error)
				*error = "The test session key must be 32 bytes";
			return false;
		}
		std::vector<std::uint8_t> blob;
		blob.reserve(sessionKey.size() + challenge.size());
		blob.insert(blob.end(), sessionKey.begin(), sessionKey.end());
		blob.insert(blob.end(), challenge.begin(), challenge.end());

		std::vector<std::uint8_t> encryptedBlob;
		if (!Crypto::RsaOaepSha1Encrypt(kSteamPublicKeyDer, sizeof(kSteamPublicKeyDer), blob.data(), blob.size(), encryptedBlob, error))
			return false;

		if (encryptedBlob.size() != 128)
		{
			if (error)
				*error = "Unexpected CM encryption response key size";
			return false;
		}

		// Response body: protocol, key size, encrypted key, CRC32, padding.
		const std::uint32_t keyCrc = Crypto::Crc32(encryptedBlob.data(), encryptedBlob.size());
		std::vector<std::uint8_t> response;
		response.reserve(164);
		AppendUint32(response, EMsg::kChannelEncryptResponse);
		AppendUint64(response, 0xFFFFFFFFFFFFFFFFull); // target job id
		AppendUint64(response, 0xFFFFFFFFFFFFFFFFull); // source job id
		AppendUint32(response, 1); // protocol
		AppendUint32(response, 128); // key size
		response.insert(response.end(), encryptedBlob.begin(), encryptedBlob.end());
		AppendUint32(response, keyCrc);
		AppendUint32(response, 0); // padding

		if (!m_impl->WriteFrame(response, error))
			return false;

		// The ChannelEncryptResult is sent in plaintext. Keep session
		// encryption disabled until that result has been read and accepted.
		SteamEnvelope result;
		if (!m_impl->WaitForMessage(EMsg::kChannelEncryptResult, 0, false, result, error))
			return false;

		// The result body is a fixed-width little-endian EResult.
		if (result.body.size() < 4)
		{
			if (error)
				*error = "Malformed CM encryption result";
			return false;
		}
		const std::uint32_t resultCode = ReadUint32(result.body.data());
		if (m_impl->config.log)
			m_impl->config.log("CM: encryption result eresult=" + std::to_string(resultCode));
		if (resultCode != 1)
		{
			if (error)
				*error = "Steam CM rejected the encryption handshake";
			return false;
		}
		if (!m_impl->cipher.Initialise(sessionKey.data()))
		{
			if (error)
				*error = "Failed to initialise the Steam session cipher";
			return false;
		}
		m_impl->encrypted = true;
		if (m_impl->config.log)
			m_impl->config.log("CM: channel encrypted=1");

		m_cellId = 0;
		return true;
	}

	bool SteamCmClient::LogOn(std::string* error)
	{
		if (!IsConnected())
		{
			if (error)
				*error = "Steam CM connection is not open";
			return false;
		}

		std::vector<std::uint8_t> body;
		Protobuf::Writer writer(body);
		writer.WriteVarint(1, kProtoVersion);
		writer.WriteVarint(5, 1561159470);                    // client_package_version
		writer.WriteVarint(7, kClientOsTypeWindows);
		writer.WriteVarint(8, 1); // should_remember_password
		writer.WriteVarint(102, 1); // supports_rate_limit_response
		// client_language (field 6) - default to english
		writer.WriteString(6, "english");
		// cell_id (field 3) - from config (0 = server picks)
		if (m_impl->config.cellId != 0)
			writer.WriteVarint(3, m_impl->config.cellId);
		// account_name (field 50) is REQUIRED for a full USER session; without it the CM
		// auths a degraded session and Player.* service calls return InvalidSteamID.
		if (!m_impl->config.accountName.empty())
			writer.WriteString(50, m_impl->config.accountName);
		else
		{
			if (error)
				*error = "Steam account name is required for a full user session; configure it via the LAN portal";
			return false;
		}
		if (!m_impl->config.refreshToken.empty())
			writer.WriteString(108, m_impl->config.refreshToken);
		// client_supplied_steam_id (field 22) - the token SteamID we're logging in as
		if (m_impl->m_steamId != 0)
			writer.WriteFixed64(22, m_impl->m_steamId);
		// machine_id (field 30) - only send if explicitly provided in config (no fallback).
		// The sentry file hash (sha_sentryfile) is required for a valid machine_id;
		// generating a deterministic fallback from the account name is invalid and
		// causes the CM to reject the logon (EResult 20). Greenhouse reference omits it.
		if (!m_impl->config.machineId.empty())
			writer.WriteBytes(30, m_impl->config.machineId.data(), m_impl->config.machineId.size());
		// machine_name (field 96) - only send if explicitly provided in config.
		if (!m_impl->config.machineName.empty())
			writer.WriteString(96, m_impl->config.machineName);
		// obfuscated_private_ip (field 11) and deprecated_obfustucated_private_ip (field 2)
		// are omitted (0) as we cannot reliably determine the local IP in AppContainer.
		// The server will use the connection's source IP.

		// Match greenhouse: logon does NOT include a jobId in the header.
		// The CM responds with ClientLogOnResponse without echoing a jobIdTarget.
		const std::vector<std::uint8_t> message = m_impl->BuildMessage(EMsg::kClientLogon, body);
		if (m_impl->config.log)
			m_impl->config.log(
				std::string("CM: logon request accountName=") + (m_impl->config.accountName.empty() ? "absent" : "present") +
				" refreshToken=" + (m_impl->config.refreshToken.empty() ? "absent" : "present") +
				" tokenSteamId=" + (SteamIdFromRefreshToken(m_impl->config.refreshToken) != 0 ? "present" : "absent") +
				" clientSteamId=" + (m_impl->m_steamId != 0 ? "present" : "absent") +
				" machineId=" + (m_impl->config.machineId.empty() ? "absent" : "present") +
				" machineName=" + (m_impl->config.machineName.empty() ? "absent" : "present") +
				" cellId=" + std::to_string(m_impl->config.cellId) + " body=" + std::to_string(body.size()) +
				" protocolVersion=" + std::to_string(kProtoVersion));
		if (!m_impl->WriteFrame(message, error))
			return false;

		SteamEnvelope response;
		if (!m_impl->WaitForMessage(EMsg::kClientLogOnResponse, 0, false, response, error))
			return false;

		const std::uint64_t headerSteamId = response.steamId;
		m_impl->m_clientSessionId = response.clientSessionId;
		m_clientSessionId = response.clientSessionId;

		// CMsgClientLogonResponse: 1 = eresult, 3 = heartbeat_seconds,
		// 7 = cell_id, 20 = client_supplied_steamid (fixed64).
		Protobuf::Reader reader(response.body.data(), response.body.size());
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		std::int32_t eresult = 0;
		std::int32_t eresultExtended = 0;
		bool hasEresultExtended = false;
		std::uint32_t heartbeat = 0;
		std::uint32_t cellId = 0;
		std::uint32_t serverTime = 0;
		std::uint32_t accountFlags = 0;
		std::uint32_t loginFailuresToMigrate = 0;
		std::uint32_t disconnectsToMigrate = 0;
		std::uint64_t steamId = 0;
		while (reader.ReadField(field, wireType))
		{
			if (field == 1 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				eresult = static_cast<std::int32_t>(value);
			}
			else if (field == 3 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				heartbeat = static_cast<std::uint32_t>(value);
			}
			else if (field == 7 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				cellId = static_cast<std::uint32_t>(value);
			}
			else if (field == 5 && wireType == Protobuf::WireType::Fixed32)
			{
				std::uint32_t value = 0;
				reader.ReadFixed32(value);
				serverTime = value;
			}
			else if (field == 6 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				accountFlags = static_cast<std::uint32_t>(value);
			}
			else if (field == 10 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				eresultExtended = static_cast<std::int32_t>(value);
				hasEresultExtended = true;
			}
			else if (field == 20 && wireType == Protobuf::WireType::Fixed64)
			{
				std::uint64_t value = 0;
				reader.ReadFixed64(value);
				steamId = value;
			}
			else if (field == 24 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				loginFailuresToMigrate = static_cast<std::uint32_t>(value);
			}
			else if (field == 25 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				disconnectsToMigrate = static_cast<std::uint32_t>(value);
			}
			else if (!reader.SkipField(wireType))
				break;
		}

		if (m_impl->config.log)
			m_impl->config.log(
				"CM: logon header_eresult=" + std::to_string(response.eResult) +
				" body_eresult=" + std::to_string(eresult) +
				" header_present=" + std::to_string(response.eResult != 0 ? 1 : 0) +
				" eresult_extended=" + std::to_string(eresultExtended) +
				" eresult_extended_present=" + std::to_string(hasEresultExtended ? 1 : 0) +
				" header_error=" + (response.errorMessage.empty() ? "absent" : "present") +
				" heartbeatSeconds=" + std::to_string(heartbeat) + " cellId=" + std::to_string(cellId) +
				" serverTime=" + std::to_string(serverTime) + " accountFlags=" + std::to_string(accountFlags) +
				" loginFailuresToMigrate=" + std::to_string(loginFailuresToMigrate) +
				" disconnectsToMigrate=" + std::to_string(disconnectsToMigrate));
		if (eresult != EResult::kOK)
		{
			if (error)
				*error = "Steam logon failed (EResult " + std::to_string(eresult) +
					(hasEresultExtended ? ", extended " + std::to_string(eresultExtended) : "") + ")";
			return false;
		}

		const bool hasBodySteamId = steamId != 0;
		if (steamId == 0)
			steamId = headerSteamId != 0 ? headerSteamId : m_impl->m_steamId;
		m_impl->m_steamId = steamId;
		m_steamId = steamId;
		if (m_impl->config.log)
			m_impl->config.log(
				"CM: logon eresult=" + std::to_string(eresult) +
				" headerSteamId=" + (headerSteamId != 0 ? "present" : "absent") +
				" bodySteamId=" + (hasBodySteamId ? "present" : "absent") +
				" accountType=" + std::to_string((steamId >> 52U) & 0x0fU) +
				" sessionId=" + (m_clientSessionId != 0 ? "present" : "absent") +
				" heartbeatSeconds=" + std::to_string(heartbeat) +
				" cellId=" + std::to_string(cellId));
		m_cellId = cellId;
		m_heartbeatIntervalMs = heartbeat * 1000;
		m_impl->m_heartbeatIntervalMs = heartbeat * 1000;
		if (!m_impl->config.refreshToken.empty() && ((steamId >> 52U) & 0x0fU) != 1)
		{
			if (error)
				*error = "Steam token logon produced an anonymous session (accountType=10); configure a Steam refresh token (JWT with your user SteamID), not an auth ticket";
			return false;
		}
		m_impl->loggedOn = true;
		return true;
	}


// ============================================================================
// QR Device Authentication (Steam mobile app sign-in)
// ============================================================================

bool SteamCmClient::LoginAnon(std::string* error)
{
	if (!IsConnected())
	{
		if (error)
			*error = "Steam CM connection is not open";
		return false;
	}

	// Anonymous logon: protocol_version=65580, client_package_version=1561159470
	std::vector<std::uint8_t> body;
	Protobuf::Writer writer(body);
	writer.WriteVarint(1, kProtoVersion);
	writer.WriteVarint(5, 1561159470);

	const std::vector<std::uint8_t> message = m_impl->BuildMessage(EMsg::kClientLogon, body);
	if (!m_impl->WriteFrame(message, error))
		return false;

	SteamEnvelope response;
	if (!m_impl->WaitForMessage(EMsg::kClientLogOnResponse, 0, false, response, error))
		return false;

	// Parse eresult
	Protobuf::Reader reader(response.body.data(), response.body.size());
	std::uint32_t field = 0;
	Protobuf::WireType wireType = Protobuf::WireType::Varint;
	std::int32_t eresult = 0;
	while (reader.ReadField(field, wireType))
	{
		if (field == 1 && wireType == Protobuf::WireType::Varint)
		{
			std::uint64_t value = 0;
			reader.ReadVarint(value);
			eresult = static_cast<std::int32_t>(value);
		}
		else if (!reader.SkipField(wireType))
			break;
	}

	if (eresult != EResult::kOK)
	{
		if (error)
			*error = "Anonymous logon failed (EResult " + std::to_string(eresult) + ")";
		return false;
	}

	// Store session ID from anonymous logon for subsequent QR calls
	m_impl->m_clientSessionId = response.clientSessionId;
	m_clientSessionId = response.clientSessionId;

	if (m_impl->config.log)
		m_impl->config.log("CM: anon logon eresult=" + std::to_string(eresult));

	return true;
}

bool SteamCmClient::QrBegin(const std::string& deviceFriendlyName, QrSession& session, std::string* error)
{
	if (!IsConnected())
	{
		if (error)
			*error = "Steam CM connection is not open";
		return false;
	}

	// Build Authentication.BeginAuthSessionViaQR#1 request
	// device_friendly_name (field 1), platform_type (field 2 = 1 for SteamClient),
	// device_details (field 3), website_id (field 4 = "Client")
	std::vector<std::uint8_t> deviceDetails;
	Protobuf::Writer ddWriter(deviceDetails);
	ddWriter.WriteString(1, deviceFriendlyName);
	ddWriter.WriteVarint(2, 1); // platform_type: k_ESteamClientPlatformType_SteamClient = 1

	std::vector<std::uint8_t> body;
	Protobuf::Writer writer(body);
	writer.WriteString(1, deviceFriendlyName);        // device_friendly_name
	writer.WriteVarint(2, 1);                          // platform_type
	writer.WriteBytes(3, deviceDetails.data(), deviceDetails.size()); // device_details
	writer.WriteString(4, "Client");                   // website_id

	std::vector<std::uint8_t> responseBody;
	if (!CallServiceMethod("Authentication", "BeginAuthSessionViaQR#1", body, responseBody, error))
		return false;

	// Parse response: client_id (field 1), challenge_url (field 2), request_id (field 3), interval (field 4)
	Protobuf::Reader reader(responseBody.data(), responseBody.size());
	std::uint32_t field = 0;
	Protobuf::WireType wireType = Protobuf::WireType::Varint;
	while (reader.ReadField(field, wireType))
	{
		if (field == 1 && wireType == Protobuf::WireType::Varint)
		{
			std::uint64_t value = 0;
			reader.ReadVarint(value);
			session.clientId = value;
		}
		else if (field == 2 && wireType == Protobuf::WireType::LengthDelimited)
		{
			std::vector<std::uint8_t> bytes;
			reader.ReadBytes(bytes);
			session.challengeUrl.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		}
		else if (field == 3 && wireType == Protobuf::WireType::LengthDelimited)
		{
			std::vector<std::uint8_t> bytes;
			reader.ReadBytes(bytes);
			session.requestId = std::move(bytes);
		}
		else if (field == 4 && wireType == Protobuf::WireType::Fixed32)
		{
			std::uint32_t value = 0;
			reader.ReadFixed32(value);
			session.pollIntervalSeconds = static_cast<float>(value);
		}
		else if (!reader.SkipField(wireType))
			break;
	}

	if (session.clientId == 0 || session.challengeUrl.empty() || session.requestId.empty())
	{
		if (error)
			*error = "QR begin response missing required fields";
		return false;
	}

	if (m_impl->config.log)
		m_impl->config.log("CM: QR begin clientId=" + std::to_string(session.clientId) +
		                   " interval=" + std::to_string(session.pollIntervalSeconds));

	return true;
}

SteamCmClient::QrPollResult SteamCmClient::QrPoll(QrSession& session, std::string& refreshToken, std::string& accountName, std::string* error)
{
	if (!IsConnected())
	{
		if (error)
			*error = "Steam CM connection is not open";
		return QrPollResult::Error;
	}

	// Build Authentication.PollAuthSessionStatus#1 request
	// client_id (field 1), request_id (field 2)
	std::vector<std::uint8_t> body;
	Protobuf::Writer writer(body);
	writer.WriteVarint(1, session.clientId);
	writer.WriteBytes(2, session.requestId.data(), session.requestId.size());

	std::vector<std::uint8_t> responseBody;
	int32_t cmError = 2;
	if (!CallServiceMethod("Authentication", "PollAuthSessionStatus#1", body, responseBody, error))
		return QrPollResult::Error;

	// Parse response:
	// client_id (field 1) - may rotate
	// challenge_url (field 2) - may rotate
	// refresh_token (field 3) - set on success
	// account_name (field 6) - set on success
	// remote_allowed (field 5) - bool
	Protobuf::Reader reader(responseBody.data(), responseBody.size());
	std::uint32_t field = 0;
	Protobuf::WireType wireType = Protobuf::WireType::Varint;
	bool hasRefreshToken = false;
	bool hasAccountName = false;
	bool clientIdRotated = false;
	bool urlRotated = false;

	while (reader.ReadField(field, wireType))
	{
		if (field == 1 && wireType == Protobuf::WireType::Varint)
		{
			std::uint64_t value = 0;
			reader.ReadVarint(value);
			if (value != 0 && value != session.clientId)
			{
				session.clientId = value;
				clientIdRotated = true;
			}
		}
		else if (field == 2 && wireType == Protobuf::WireType::LengthDelimited)
		{
			std::vector<std::uint8_t> bytes;
			reader.ReadBytes(bytes);
			if (!bytes.empty())
			{
				std::string newUrl(reinterpret_cast<const char*>(bytes.data()), bytes.size());
				if (newUrl != session.challengeUrl)
				{
					session.challengeUrl = std::move(newUrl);
					urlRotated = true;
				}
			}
		}
		else if (field == 3 && wireType == Protobuf::WireType::LengthDelimited)
		{
			std::vector<std::uint8_t> bytes;
			reader.ReadBytes(bytes);
			refreshToken.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
			hasRefreshToken = true;
		}
		else if (field == 6 && wireType == Protobuf::WireType::LengthDelimited)
		{
			std::vector<std::uint8_t> bytes;
			reader.ReadBytes(bytes);
			accountName.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
			hasAccountName = true;
		}
		else if (field == 5 && wireType == Protobuf::WireType::Varint)
		{
			std::uint64_t value = 0;
			reader.ReadVarint(value);
			// remote_allowed = (value != 0)
		}
		else if (!reader.SkipField(wireType))
			break;
	}

	if (m_impl->config.log)
		m_impl->config.log("CM: QR poll eresult=" + std::to_string(cmError) +
		                   " rotated=" + (clientIdRotated || urlRotated ? "true" : "false") +
		                   " hasToken=" + (hasRefreshToken ? "true" : "false"));

	// Map EResult to QrPollResult
	// Steam protocol values for Authentication.PollAuthSessionStatus:
	// 1 = OK (success, refresh_token + account_name present)
	// 2 = Pending (waiting for user scan/approval, or challenge rotated)
	// 26 = Timeout (expired)
	// 9 = InvalidParam (canceled/invalid)
	// other = error
	// Note: EResult::kInvalid = 2 is "pending" in this context, not a failure
	// EResult::kTimeout = 69 is network timeout; QR expired uses 26 (different from kTimeout)
	switch (cmError)
	{
		case EResult::kOK: // 1
			if (hasRefreshToken && hasAccountName)
				return QrPollResult::Approved;
			return QrPollResult::Error;
		case 2: // EResult::kInvalid = 2 means "pending" for QR auth
			if (clientIdRotated || urlRotated)
				return QrPollResult::Waiting; // Challenge rotated
			return QrPollResult::Scanned;
		case 26: // Timeout/expired (different from EResult::kTimeout=69)
			return QrPollResult::Expired;
		case 9: // InvalidParam = canceled
			return QrPollResult::Canceled;
		default:
			return QrPollResult::Error;
	}
}

	bool SteamCmClient::GetProductInfo(std::uint32_t appId, ProductInfo& productInfo, std::string* error)
	{
		if (!IsConnected() || !m_impl->loggedOn)
		{
			if (error)
				*error = "Steam CM session is not logged on";
			return false;
		}

		// CMsgClientPICSAccessTokenRequest: 2 = repeated appids.
		// Paid apps such as Titanfall 2 require this token in the subsequent
		// product-info request. Public apps may return zero/denied; that is still
		// a valid response and we continue without a token (greenhouse behavior).
		std::uint64_t accessToken = 0;
		{
			std::vector<std::uint8_t> tokenBody;
			Protobuf::Writer tokenWriter(tokenBody);
			tokenWriter.WriteVarint(2, appId);
			const std::uint64_t tokenJobId = m_impl->nextJobId++;
			const std::vector<std::uint8_t> tokenMessage =
				m_impl->BuildMessage(EMsg::kClientPICSAccessTokenRequest, tokenBody, tokenJobId);
			if (!m_impl->WriteFrame(tokenMessage, error))
				return false;

			SteamEnvelope tokenResponse;
			if (!m_impl->WaitForMessage(EMsg::kClientPICSAccessTokenResponse, tokenJobId, false, tokenResponse, error))
			{
				if (error && !error->empty())
					*error = "PICS access token request failed: " + *error;
				return false;
			}

			// CMsgClientPICSAccessTokenResponse: 3 = repeated AppToken.
			// AppToken: 1 = appid, 2 = access_token (both varints).
			Protobuf::Reader tokenReader(tokenResponse.body.data(), tokenResponse.body.size());
			std::uint32_t tokenField = 0;
			Protobuf::WireType tokenWire = Protobuf::WireType::Varint;
			while (tokenReader.ReadField(tokenField, tokenWire))
			{
				if (tokenField == 3 && tokenWire == Protobuf::WireType::LengthDelimited)
				{
					std::vector<std::uint8_t> tokenEntry;
					if (!tokenReader.ReadBytes(tokenEntry))
						break;
					Protobuf::Reader entryReader(tokenEntry.data(), tokenEntry.size());
					std::uint32_t entryField = 0;
					Protobuf::WireType entryWire = Protobuf::WireType::Varint;
					std::uint32_t entryAppId = 0;
					std::uint64_t entryToken = 0;
					while (entryReader.ReadField(entryField, entryWire))
					{
						if (entryField == 1 && entryWire == Protobuf::WireType::Varint)
						{
							std::uint64_t value = 0;
							entryReader.ReadVarint(value);
							entryAppId = static_cast<std::uint32_t>(value);
						}
						else if (entryField == 2 && entryWire == Protobuf::WireType::Varint)
						{
							entryReader.ReadVarint(entryToken);
						}
						else if (!entryReader.SkipField(entryWire))
							break;
					}
					if (entryAppId == appId)
						accessToken = entryToken;
				}
				else if (!tokenReader.SkipField(tokenWire))
					break;
			}
		}

		// CMsgClientPICSProductInfoRequest:
		// 1 = repeated package info, 2 = repeated app info.
		// CMsgClientPICSAppInfo: 1 = appid, 2 = access token.
		std::vector<std::uint8_t> appInfo;
		Protobuf::Writer appWriter(appInfo);
		appWriter.WriteVarint(1, appId);
		if (accessToken != 0)
			appWriter.WriteVarint(2, accessToken);

		std::vector<std::uint8_t> body;
		Protobuf::Writer writer(body);
		writer.WriteMessage(2, appInfo);
		writer.WriteVarint(3, 0); // meta_data_only = false (match greenhouse)

		const std::uint64_t jobId = m_impl->nextJobId++;
		const std::vector<std::uint8_t> message = m_impl->BuildMessage(EMsg::kClientPICSProductInfoRequest, body, jobId);
		if (!m_impl->WriteFrame(message, error))
			return false;

		// The PICS response may be split across several messages; the
		// response_pending flag (field 6) tells us whether to keep waiting.
		std::vector<SteamEnvelope> responses;
		bool pending = true;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_impl->config.timeoutMs);
		while (pending)
		{
			if (std::chrono::steady_clock::now() > deadline)
			{
				if (error)
					*error = "Timed out waiting for the PICS product info response";
				return false;
			}

			SteamEnvelope response;
			if (!m_impl->WaitForMessage(EMsg::kClientPICSProductInfoResponse, jobId, false, response, error))
				return false;
			responses.push_back(response);

			Protobuf::Reader reader(response.body.data(), response.body.size());
			std::uint32_t field = 0;
			Protobuf::WireType wireType = Protobuf::WireType::Varint;
			pending = false;
			while (reader.ReadField(field, wireType))
			{
				if (field == 6 && wireType == Protobuf::WireType::Varint)
				{
					std::uint64_t value = 0;
					reader.ReadVarint(value);
					pending = (value != 0);
				}
				else if (!reader.SkipField(wireType))
					break;
			}
		}

		// Merge the app info payloads from all responses.
		productInfo = ProductInfo {};
		productInfo.appId = appId;
		for (const SteamEnvelope& response : responses)
		{
			Protobuf::Reader reader(response.body.data(), response.body.size());
			std::uint32_t field = 0;
			Protobuf::WireType wireType = Protobuf::WireType::Varint;
			while (reader.ReadField(field, wireType))
			{
				if (field == 1 && wireType == Protobuf::WireType::LengthDelimited)
				{
					std::vector<std::uint8_t> appInfo;
					if (!reader.ReadBytes(appInfo))
						break;
					ParseAppInfo(appInfo, productInfo);
				}
				else if (!reader.SkipField(wireType))
					break;
			}
		}

		if (productInfo.depots.empty())
		{
			if (error)
				*error = "PICS product info contained no depots for app " + std::to_string(appId);
			return false;
		}
		return true;
	}

	bool SteamCmClient::GetDepotDecryptionKey(std::uint32_t appId, std::uint32_t depotId, DepotKeyResult& result, std::string* error)
	{
		if (!IsConnected() || !m_impl->loggedOn)
		{
			if (error)
				*error = "Steam CM session is not logged on";
			return false;
		}

		// CMsgClientGetDepotDecryptionKey: 1 = depot_id, 2 = app_id.
		std::vector<std::uint8_t> body;
		Protobuf::Writer writer(body);
		writer.WriteVarint(1, depotId);
		writer.WriteVarint(2, appId);

		const std::uint64_t jobId = m_impl->nextJobId++;
		const std::vector<std::uint8_t> message = m_impl->BuildMessage(EMsg::kClientGetDepotDecryptionKey, body, jobId);
		if (!m_impl->WriteFrame(message, error))
			return false;

		SteamEnvelope response;
		if (!m_impl->WaitForMessage(EMsg::kClientGetDepotDecryptionKeyResponse, jobId, true, response, error))
			return false;

		// CMsgClientGetDepotDecryptionKeyResponse:
		// 1 = eresult, 2 = depot_id, 3 = depot key (bytes).
		Protobuf::Reader reader(response.body.data(), response.body.size());
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		result = DepotKeyResult {};
		while (reader.ReadField(field, wireType))
		{
			if (field == 1 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				result.eResult = static_cast<std::int32_t>(value);
			}
			else if (field == 3 && wireType == Protobuf::WireType::LengthDelimited)
			{
				std::vector<std::uint8_t> key;
				if (!reader.ReadBytes(key))
					break;
				result.key = std::move(key);
			}
			else if (!reader.SkipField(wireType))
				break;
		}

		if (result.eResult != EResult::kOK)
		{
			if (error)
				*error = "Failed to obtain the depot decryption key (EResult " + std::to_string(result.eResult) +
					", app=" + std::to_string(appId) + ", depot=" + std::to_string(depotId) +
					", accountType=" + std::to_string((m_steamId >> 52U) & 0x0fU) + ")";
			return false;
		}
		if (result.key.size() != Crypto::kAesKeySize)
		{
			if (error)
				*error = "Steam returned an unexpected depot key length";
			return false;
		}
		return true;
	}

	bool SteamCmClient::GetServersForSteamPipe(std::vector<CdnServer>& servers, std::string* error)
	{
		// CContentServerDirectory_GetServersForSteamPipe_Request:
		// 1 = cell_id, 2 = max_servers.
		std::vector<std::uint8_t> requestBody;
		Protobuf::Writer requestWriter(requestBody);
		requestWriter.WriteVarint(1, m_cellId);
		requestWriter.WriteVarint(2, 100);

		std::vector<std::uint8_t> responseBody;
		if (!CallServiceMethod("ContentServerDirectory", "GetServersForSteamPipe", requestBody, responseBody, error))
			return false;

		servers.clear();
		// CContentServerDirectory_GetServersForSteamPipe_Response: 1 = servers.
		Protobuf::Reader reader(responseBody.data(), responseBody.size());
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		while (reader.ReadField(field, wireType))
		{
			if (field == 1 && wireType == Protobuf::WireType::LengthDelimited)
			{
				std::vector<std::uint8_t> server;
				if (!reader.ReadBytes(server))
					break;
				CdnServer parsed;
				if (ParseCdnServer(server, parsed))
					servers.push_back(std::move(parsed));
			}
			else if (!reader.SkipField(wireType))
				break;
		}

		if (servers.empty())
		{
			if (error)
				*error = "The content server directory returned no servers";
			return false;
		}
		return true;
	}

	bool SteamCmClient::GetManifestRequestCode(
		std::uint32_t appId, std::uint32_t depotId, std::uint64_t manifestId, std::uint64_t& requestCode, std::string* error)
	{
		// CContentServerDirectory_GetManifestRequestCode_Request:
		// 1 = app_id, 2 = depot_id, 3 = manifest_id, 4 = app_branch,
		// 5 = branch_password_hash.
		std::vector<std::uint8_t> requestBody;
		Protobuf::Writer requestWriter(requestBody);
		requestWriter.WriteVarint(1, appId);
		requestWriter.WriteVarint(2, depotId);
		requestWriter.WriteVarint(3, manifestId);

		std::vector<std::uint8_t> responseBody;
		if (!CallServiceMethod("ContentServerDirectory", "GetManifestRequestCode", requestBody, responseBody, error))
			return false;

		// CContentServerDirectory_GetManifestRequestCode_Response:
		// 1 = manifest_request_code. EResult is carried by the protobuf header.
		Protobuf::Reader reader(responseBody.data(), responseBody.size());
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		requestCode = 0;
		while (reader.ReadField(field, wireType))
		{
			if (field == 1 && wireType == Protobuf::WireType::Varint)
			{
				std::uint64_t value = 0;
				reader.ReadVarint(value);
				requestCode = value;
			}
			else if (!reader.SkipField(wireType))
				break;
		}

		if (requestCode == 0)
		{
			if (error)
				*error = "Steam did not grant a manifest request code";
			return false;
		}
		return true;
	}

	bool SteamCmClient::GetCdnAuthToken(
		std::uint32_t appId, std::uint32_t depotId, const std::string& hostName, CdnAuth& auth, std::string* error)
	{
		// CContentServerDirectory_GetCDNAuthToken_Request:
		// 1 = app_id, 2 = depot_id, 3 = host_name.
		std::vector<std::uint8_t> requestBody;
		Protobuf::Writer requestWriter(requestBody);
		requestWriter.WriteVarint(1, appId);
		requestWriter.WriteVarint(2, depotId);
		requestWriter.WriteString(3, hostName);

		std::vector<std::uint8_t> responseBody;
		if (!CallServiceMethod("ContentServerDirectory", "GetCDNAuthToken", requestBody, responseBody, error))
			return false;

		// CContentServerDirectory_GetCDNAuthToken_Response:
		// 1 = token, 2 = expiration_time.
		Protobuf::Reader reader(responseBody.data(), responseBody.size());
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		auth = CdnAuth {};
		while (reader.ReadField(field, wireType))
		{
			if (field == 1 && wireType == Protobuf::WireType::LengthDelimited)
			{
				std::string token;
				if (!reader.ReadString(token))
					break;
				auth.token = std::move(token);
			}
			else if (!reader.SkipField(wireType))
				break;
		}

		if (auth.token.empty())
		{
			if (error)
				*error = "Steam did not return a CDN auth token";
			return false;
		}
		return true;
	}

	bool SteamCmClient::SendHeartbeat()
	{
		if (!IsConnected() || !m_impl->loggedOn)
			return false;

		// CMsgClientHeartBeat is an empty protobuf body.
		const std::vector<std::uint8_t> message = m_impl->BuildMessage(EMsg::kClientHeartBeat, {});
		std::string error;
		return m_impl->WriteFrame(message, &error);
	}

	std::vector<std::uint8_t> SteamCmClient::BuildUnifiedMessage(
		const std::string& methodName,
		const std::vector<std::uint8_t>& requestBody,
		std::uint64_t jobIdSource,
		std::uint64_t steamId,
		std::uint32_t clientSessionId)
	{
		std::vector<std::uint8_t> header;
		Protobuf::Writer headerWriter(header);
		if (steamId != 0)
			headerWriter.WriteFixed64(1, steamId);
		if (clientSessionId != 0)
			headerWriter.WriteVarint(2, clientSessionId);
		headerWriter.WriteFixed64(10, jobIdSource);
		headerWriter.WriteString(12, methodName);

		std::vector<std::uint8_t> message;
		AppendUint32(message, EMsg::kServiceMethodCallFromClient | 0x80000000u);
		AppendUint32(message, static_cast<std::uint32_t>(header.size()));
		message.insert(message.end(), header.begin(), header.end());
		message.insert(message.end(), requestBody.begin(), requestBody.end());
		return message;
	}

	bool SteamCmClient::CallServiceMethod(
		const std::string& service,
		const std::string& method,
		const std::vector<std::uint8_t>& requestBody,
		std::vector<std::uint8_t>& responseBody,
		std::string* error)
	{
		if (!IsConnected() || !m_impl->loggedOn)
		{
			if (error)
				*error = "Steam CM session is not logged on";
			return false;
		}

		// Unified messages carry Service.Method#version in target_job_name
		// (header field 12). The body is the request protobuf itself, not a
		// CMsgClientServiceMethodCall wrapper.
		const std::string methodName = service + "." + method + "#1";
		const std::uint64_t jobId = m_impl->nextJobId++;
		const std::vector<std::uint8_t> message =
			BuildUnifiedMessage(methodName, requestBody, jobId, m_steamId, m_clientSessionId);
		if (!m_impl->WriteFrame(message, error))
			return false;

		SteamEnvelope response;
		if (!m_impl->WaitForMessage(EMsg::kServiceMethodResponse, jobId, true, response, error))
			return false;

		if (response.eResult != EResult::kOK)
		{
			if (error)
			{
				*error = "Steam service call " + methodName + " failed (EResult " + std::to_string(response.eResult) + ")";
				if (!response.errorMessage.empty())
					*error += ": " + response.errorMessage;
			}
			return false;
		}
		if (response.body.empty())
		{
			if (error)
				*error = "Steam service call " + methodName + " returned an empty body";
			return false;
		}

		responseBody = std::move(response.body);
		return true;
	}

	bool SteamCmClient::DecodeEnvelope(const std::uint8_t* data, std::size_t size, SteamEnvelope& envelope, std::string* error)
	{
		envelope = SteamEnvelope {};
		if (!data || size < 8)
		{
			if (error)
				*error = "Steam message is too short";
			return false;
		}

		const std::uint32_t rawMsg = ReadUint32(data);
		const std::uint32_t msgType = rawMsg & 0x7fffffffu;
		const bool isProtobuf = (rawMsg & 0x80000000u) != 0;
		envelope.msgType = msgType;

		// Channel encryption messages use the standard 20 byte MsgHdr:
		// [uint32 emsg][int64 target job id][int64 source job id].
		if (msgType == EMsg::kChannelEncryptRequest || msgType == EMsg::kChannelEncryptResponse || msgType == EMsg::kChannelEncryptResult)
		{
			if (size < 20)
			{
				if (error)
					*error = "Steam encryption message is too short";
				return false;
			}
			envelope.jobIdTarget = ReadUint64(data + 4);
			envelope.jobIdSource = ReadUint64(data + 12);
			envelope.body.assign(data + 20, data + size);
			return true;
		}

		if (isProtobuf)
		{
			// Protobuf-framed message: [uint32 msgType|0x80000000][uint32 headerLength][protobuf header][body]
			const std::uint32_t headerLength = ReadUint32(data + 4);
			if (headerLength > size - 8)
			{
				if (error)
					*error = "Steam message header length is invalid";
				return false;
			}

			// Parse the protobuf header.
			Protobuf::Reader headerReader(data + 8, headerLength);
			std::uint32_t field = 0;
			Protobuf::WireType wireType = Protobuf::WireType::Varint;
			while (headerReader.ReadField(field, wireType))
			{
				switch (field)
				{
				case 1:
					if (wireType == Protobuf::WireType::Fixed64)
					{
						std::uint64_t value = 0;
						if (!headerReader.ReadFixed64(value))
						{
							if (error)
								*error = "Steam CM: failed to read field 1 (Fixed64)";
							return false;
						}
						envelope.steamId = value;
					}
					else if (!headerReader.SkipField(wireType))
						return false;
					break;
				case 2:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						if (!headerReader.ReadVarint(value))
						{
							if (error)
								*error = "Steam CM: failed to read field 2 (Varint)";
							return false;
						}
						envelope.clientSessionId = static_cast<std::uint32_t>(value);
					}
					else if (!headerReader.SkipField(wireType))
						return false;
					break;
				case 3:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						if (!headerReader.ReadVarint(value))
						{
							if (error)
								*error = "Steam CM: failed to read field 3 (Varint)";
							return false;
						}
						envelope.routingAppId = static_cast<std::uint32_t>(value);
					}
					else if (!headerReader.SkipField(wireType))
						return false;
					break;
				case 10:
					if (wireType == Protobuf::WireType::Fixed64)
					{
						std::uint64_t value = 0;
						if (!headerReader.ReadFixed64(value))
						{
							if (error)
								*error = "Steam CM: failed to read field 10 (Fixed64)";
							return false;
						}
						envelope.jobIdSource = value;
					}
					else if (!headerReader.SkipField(wireType))
						return false;
					break;
				case 11:
					if (wireType == Protobuf::WireType::Fixed64)
					{
						std::uint64_t value = 0;
						if (!headerReader.ReadFixed64(value))
						{
							if (error)
								*error = "Steam CM: failed to read field 11 (Fixed64)";
							return false;
						}
						envelope.jobIdTarget = value;
					}
					else if (!headerReader.SkipField(wireType))
						return false;
					break;
				case 13:
					if (wireType == Protobuf::WireType::Varint)
					{
						std::uint64_t value = 0;
						if (!headerReader.ReadVarint(value))
						{
							if (error)
								*error = "Steam CM: failed to read field 13 (Varint)";
							return false;
						}
						envelope.eResult = static_cast<std::int32_t>(value);
					}
					else if (!headerReader.SkipField(wireType))
						return false;
					break;
				case 14:
					if (wireType == Protobuf::WireType::LengthDelimited)
					{
						std::string text;
						if (!headerReader.ReadString(text))
						{
							if (error)
								*error = "Steam CM: failed to read field 14 (LengthDelimited)";
							return false;
						}
						envelope.errorMessage = std::move(text);
					}
					else if (!headerReader.SkipField(wireType))
						return false;
					break;
				default:
					if (!headerReader.SkipField(wireType))
						return false;
					break;
				}
			}

			envelope.body.assign(data + 8 + headerLength, data + size);
			return true;
		}
		else
		{
			// Legacy-framed message (ExtendedMsgHdr or MsgHdr).
			// ExtendedMsgHdr (36 bytes): [uint32 emsg][uint8 headerSize][uint16 headerVersion][int64 targetJobID][int64 sourceJobID][uint8 headerCanary][uint64 steamID][int32 sessionID]
			// MsgHdr (20 bytes): [uint32 emsg][int64 targetJobID][int64 sourceJobID]
			if (size >= 36)
			{
				const std::uint8_t headerSize = data[4];
				const std::uint16_t headerVersion = ReadUint16(data + 5);
				if (headerSize == 36 && headerVersion == 2)
				{
					// ExtendedMsgHdr
					if (size < 36)
					{
						if (error)
							*error = "Steam extended message is too short";
						return false;
					}
					envelope.jobIdTarget = ReadUint64(data + 7);
					envelope.jobIdSource = ReadUint64(data + 15);
					envelope.steamId = ReadUint64(data + 24);
					envelope.clientSessionId = static_cast<std::uint32_t>(ReadUint32(data + 32));
					envelope.body.assign(data + 36, data + size);
					return true;
				}
			}

			// Fall back to basic MsgHdr (20 bytes)
			if (size < 20)
			{
				if (error)
					*error = "Steam legacy message is too short";
				return false;
			}
			envelope.jobIdTarget = ReadUint64(data + 4);
			envelope.jobIdSource = ReadUint64(data + 12);
			envelope.body.assign(data + 20, data + size);
			return true;
		}
	}

	bool SteamCmClient::DecodeMulti(const std::uint8_t* data, std::size_t size, std::vector<SteamEnvelope>& messages, std::string* error)
	{
		messages.clear();
		if (!data || size < 8)
		{
			if (error)
				*error = "Steam message is too short";
			return false;
		}

		const std::uint32_t msgType = ReadUint32(data) & 0x7fffffffu;
		if (msgType != EMsg::kMulti)
			return false;

		// A protobuf framed message is laid out as:
		//   [uint32 msgType][uint32 headerLength][protobuf header][body]
		// The body of a Multi message is a `CMsgMulti` protobuf:
		//   1 = size_unzipped, 2 = message_body (the gzip compressed payload).
		const std::uint32_t headerLength = ReadUint32(data + 4);
		if (headerLength > size - 8)
		{
			if (error)
				*error = "Steam Multi header length is invalid";
			return false;
		}

		const std::uint8_t* bodyStart = data + 8 + headerLength;
		const std::size_t bodySize = size - 8 - headerLength;

		// CMsgMulti: 1 = size_unzipped, 2 = message_body.
		Protobuf::Reader multiReader(bodyStart, bodySize);
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		std::uint64_t sizeUnzipped = 0;
		std::vector<std::uint8_t> payloads;
		while (multiReader.ReadField(field, wireType))
		{
			if (field == 1 && wireType == Protobuf::WireType::Varint)
			{
				if (!multiReader.ReadVarint(sizeUnzipped))
				{
					if (error)
						*error = "Steam CM: failed to read Multi field 1 (Varint, size_unzipped)";
					return false;
				}
			}
			else if (field == 2 && wireType == Protobuf::WireType::LengthDelimited)
			{
				std::vector<std::uint8_t> payload;
				if (!multiReader.ReadBytes(payload))
				{
					if (error)
						*error = "Steam CM: failed to read Multi field 2 (LengthDelimited, message_body)";
					return false;
				}
				if (!payloads.empty())
					payloads.insert(payloads.end(), payload.begin(), payload.end());
				else
					payloads = std::move(payload);
			}
			else if (!multiReader.SkipField(wireType))
				break;
		}

		if (payloads.empty())
		{
			if (error)
				*error = "Steam Multi message has no payload";
			return false;
		}

		// `message_body` holds the gzip compressed stream of length prefixed
		// sub-messages. When size_unzipped is zero the payload is not
		// compressed and holds the sub-messages directly.
		const std::size_t compressedSize = payloads.size();
		if (sizeUnzipped > kMaxMultiUncompressedBytes)
		{
			if (error)
				*error = "Steam Multi uncompressed size exceeds the limit: sizeUnzipped=" + std::to_string(sizeUnzipped) +
						 ", compressedSize=" + std::to_string(compressedSize);
			return false;
		}

		std::vector<std::uint8_t> body = std::move(payloads);
		if (sizeUnzipped > 0)
		{
			std::vector<std::uint8_t> decompressed;
			std::string decodeError;
			if (!Deflate::Gunzip(body.data(), body.size(), static_cast<std::size_t>(sizeUnzipped), decompressed, &decodeError))
			{
				if (error)
					*error = "Failed to decompress the Steam Multi message: " + decodeError;
				return false;
			}
			body = std::move(decompressed);
			if (body.size() != static_cast<std::size_t>(sizeUnzipped))
			{
				if (error)
					*error = "Steam Multi uncompressed size mismatch: expected=" + std::to_string(sizeUnzipped) +
							 ", actual=" + std::to_string(body.size());
				return false;
			}
		}

		// The (possibly decompressed) body is a sequence of length-prefixed
		// sub-messages.
		std::size_t offset = 0;
		std::size_t subIndex = 0;
		while (offset + 4 <= body.size())
		{
			const std::uint32_t subSize = ReadUint32(body.data() + offset);
			const std::size_t payloadOffset = offset + 4;
			if (subSize == 0 || subSize > body.size() - payloadOffset)
			{
				if (error)
					*error = "Corrupt Steam Multi sub-message: subIndex=" + std::to_string(subIndex) +
							 ", offset=" + std::to_string(offset) + ", payloadOffset=" + std::to_string(payloadOffset) +
							 ", subSize=" + std::to_string(subSize) + ", sizeUnzipped=" + std::to_string(sizeUnzipped) +
							 ", compressedSize=" + std::to_string(compressedSize) + ", bodySize=" + std::to_string(body.size());
				return false;
			}
			SteamEnvelope envelope;
			std::string decodeError;
			if (!DecodeEnvelope(body.data() + payloadOffset, subSize, envelope, &decodeError))
			{
				if (error)
				{
					*error = "Failed to decode a Steam Multi sub-message: subIndex=" + std::to_string(subIndex) +
							 ", offset=" + std::to_string(offset) + ", payloadOffset=" + std::to_string(payloadOffset) +
							 ", subSize=" + std::to_string(subSize) + ", sizeUnzipped=" + std::to_string(sizeUnzipped) +
							 ", compressedSize=" + std::to_string(compressedSize) + ", bodySize=" + std::to_string(body.size());
					if (!decodeError.empty())
						*error += ": " + decodeError;
				}
				return false;
			}
			messages.push_back(std::move(envelope));
			offset = payloadOffset + subSize;
			++subIndex;
		}

		if (offset != body.size())
		{
			if (error)
				*error = "Steam Multi message has trailing bytes: trailingBytes=" + std::to_string(body.size() - offset) +
						 ", bodySize=" + std::to_string(body.size());
			return false;
		}

		return true;
	}

} // namespace NS::Steam
