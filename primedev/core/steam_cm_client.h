#pragma once

// Native Steam Content Manager client for the UWP depot transport.
//
// Uses Windows.Networking.Sockets.StreamSocket so it runs inside an
// AppContainer (no raw sockets, no WinSock). The protocol implementation is
// platform independent so it can be unit tested on the host toolchain.

#include "steam_transport_types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace NS::Steam
{
	// Abstraction over the byte stream so the CM protocol can be tested with
	// mocked transports. The UWP build supplies a StreamSocket implementation;
	// the host tests supply in-memory pipes.
	class IByteStream
	{
	public:
		virtual ~IByteStream() = default;

		// Reads up to `size` bytes with the given timeout. Returns the number
		// of bytes read; 0 means the peer closed the connection or timeout.
		// timeoutMs = 0 means no timeout (blocking).
		virtual std::size_t Read(std::uint8_t* buffer, std::size_t size, std::uint32_t timeoutMs) = 0;

		// Writes exactly `size` bytes. Returns false on failure.
		virtual bool Write(const std::uint8_t* buffer, std::size_t size) = 0;

		// Flushes any buffered writes.
		virtual bool Flush() { return true; }

		virtual void Close() {}
	};

	// Factory for the platform byte stream. Returns nullptr on failure.
	using ByteStreamFactory = std::function<std::unique_ptr<IByteStream>(const std::string& host, std::uint16_t port)>;
	using CmLogCallback = std::function<void(const std::string& message)>;

	// Creates the platform byte stream. On Windows this uses
	// Windows.Networking.Sockets.StreamSocket so it is AppContainer safe; on
	// other platforms it uses a BSD socket (host builds / unit tests only).
	std::unique_ptr<IByteStream> CreatePlatformByteStream(
		const std::string& host, std::uint16_t port, std::string* error, CmLogCallback log = {});

	// Configuration for a Steam CM connection.
	struct CmClientConfig
	{
		static constexpr const char* DefaultHost = "ext1-sea1.steamserver.net";
		static constexpr std::uint16_t DefaultPort = 27017;

		std::string host = DefaultHost;
		std::uint16_t port = DefaultPort;
		// Steam account name (used for the logon request).
		std::string accountName;
		// The stored refresh token. Never logged.
		std::string refreshToken;
		// Optional client supplied SteamID (0 means "not supplied").
		std::uint64_t steamId = 0;
		// Preferred cell id (0 = let the server pick).
		std::uint32_t cellId = 0;
		// Milliseconds to wait for the CM to answer a request.
		std::uint32_t timeoutMs = 30000;
		// Overrides the default StreamSocket factory (used by tests).
		ByteStreamFactory streamFactory;
		// Optional machine identifier (persistent, opaque bytes). If empty, a
		// deterministic fallback is derived from the account name.
		std::vector<std::uint8_t> machineId;
		// Optional human-readable machine name.
		std::string machineName;
		// Optional 32-byte session key for encrypted mock-server tests.
		// Production callers must leave this empty to generate a random key.
		std::vector<std::uint8_t> sessionKeyForTesting;
		// Optional protocol diagnostics. Receives message types/sizes only;
		// callers must never attach tokens or payload contents.
		CmLogCallback log;
	};

	// Result of a CM client session (used by RunCmClient).
	struct CmClientResult
	{
		// The selected CDN server host:port.
		std::string cdnHost;
		// The depot key (raw 32 bytes).
		std::vector<std::uint8_t> depotKey;
		// The encrypted session key for CDN authentication.
		std::vector<std::uint8_t> sessionKey;
		// The Steam ID assigned by the CM.
		std::uint64_t steamId = 0;
		// The HMAC secret for CDN requests.
		std::vector<std::uint8_t> hmacSecret;
		// Server-provided cell ID.
		std::uint32_t cellId = 0;
	}; // struct CmClientResult

	// Native Steam Content Manager client.
	class SteamCmClient
	{
	public:
		SteamCmClient();
		~SteamCmClient();

		SteamCmClient(const SteamCmClient&) = delete;
		SteamCmClient& operator=(const SteamCmClient&) = delete;

		// Connects to the CM and performs the RSA-OAEP channel encryption
		// handshake. Must succeed before any other call.
		bool Connect(const CmClientConfig& config, std::string* error);

		// Convenience overload with default configuration for anonymous/QR auth flow.
		// Uses the default CM endpoint and no credentials.
		bool Connect(std::string* error = nullptr)
		{
			CmClientConfig config;
			return Connect(config, error);
		}

		// Closes the connection and releases all session state.
		void Disconnect();

		bool IsConnected() const;

		// Logs on with the configured refresh token.
		bool LogOn(std::string* error);

		// Requests product info for the given app id (PICS).
		bool GetProductInfo(std::uint32_t appId, ProductInfo& productInfo, std::string* error);

		// Requests the 32 byte depot decryption key.
		bool GetDepotDecryptionKey(std::uint32_t appId, std::uint32_t depotId, DepotKeyResult& result, std::string* error);

		// Calls ContentServerDirectory::GetServersForSteamPipe.
		bool GetServersForSteamPipe(std::vector<CdnServer>& servers, std::string* error);

		// Calls ContentServerDirectory::GetManifestRequestCode.
		bool GetManifestRequestCode(
			std::uint32_t appId, std::uint32_t depotId, std::uint64_t manifestId, std::uint64_t& requestCode, std::string* error);

		// Calls ContentServerDirectory.GetCDNAuthToken#1.
		bool GetCdnAuthToken(std::uint32_t appId, std::uint32_t depotId, const std::string& hostName, CdnAuth& auth, std::string* error);

		// Sends a heartbeat (used by the background keep-alive thread).
		bool SendHeartbeat();

		// The negotiated heartbeat interval in milliseconds (0 when unknown).
		std::uint32_t HeartbeatIntervalMs() const { return m_heartbeatIntervalMs; }

		// The steam id assigned by the CM after a successful logon.
		std::uint64_t SteamId() const { return m_steamId; }

		// The session id assigned by the CM after a successful logon.
		std::uint32_t ClientSessionId() const { return m_clientSessionId; }

		// The cell id reported by the CM.
		std::uint32_t CellId() const { return m_cellId; }

		// Extracts the individual user SteamID from a Steam refresh-token JWT
		// (`sub` claim). Returns 0 for malformed/non-JWT input. Never logs it.
		static std::uint64_t SteamIdFromRefreshToken(const std::string& refreshToken);

		// QR Device Authentication (Steam mobile app sign-in)
		// Result of a QR poll operation.
		enum class QrPollResult : int32_t
		{
			Waiting = 0,      // User has not scanned yet (EResult 2/pending)
			Scanned = 1,      // User scanned but not approved yet
			Approved = 2,     // User approved; refresh_token and account_name available
			Expired = 3,      // QR code expired (EResult 26/Timeout)
			Canceled = 4,     // User canceled or session invalidated
			Error = 5         // Other error (EResult != 1,2,26)
		};

		// Initiates a QR sign-in session. Returns a QrSession with challenge URL and poll interval.
		// Caller must render the URL as a QR code and poll with QrPoll.
		struct QrSession
		{
			std::uint64_t clientId = 0;
			std::vector<std::uint8_t> requestId;
			std::string challengeUrl;
			float pollIntervalSeconds = 5.0f;
		};

		// Begins a QR authentication session. Requires anonymous logon first (LoginAnon).
		// Returns true on success; populates session with challenge URL, client ID, request ID, and poll interval.
		bool QrBegin(const std::string& deviceFriendlyName, QrSession& session, std::string* error);

		// Polls the QR authentication session for completion.
		// Returns QrPollResult indicating the current state.
		// On Approved, populates refreshToken and accountName.
		// On challenge rotation, updates session.clientId, session.challengeUrl and returns Waiting.
		QrPollResult QrPoll(QrSession& session, std::string& refreshToken, std::string& accountName, std::string* error);

		// Logs on anonymously (required before QR auth).
		bool LoginAnon(std::string* error);

		// Exposed for unit testing: builds the canonical unified-message wire
		// format (target_job_name in the header, raw request protobuf body).
		static std::vector<std::uint8_t> BuildUnifiedMessage(
			const std::string& methodName,
			const std::vector<std::uint8_t>& requestBody,
			std::uint64_t jobIdSource,
			std::uint64_t steamId = 0,
			std::uint32_t clientSessionId = 0);

		// Exposed for unit testing: decodes a raw CM frame payload into a
		// message envelope (handles the protobuf header and Multi unwrapping).
		static bool DecodeEnvelope(const std::uint8_t* data, std::size_t size, SteamEnvelope& envelope, std::string* error);

		// Exposed for unit testing: unwraps a Multi message payload into the
		// individual sub-messages.
		static bool DecodeMulti(const std::uint8_t* data, std::size_t size, std::vector<SteamEnvelope>& messages, std::string* error);

		// Exposed for unit testing: parses a CMsgClientPICSAppInfo payload.
		static void ParseAppInfo(const std::vector<std::uint8_t>& data, ProductInfo& productInfo);

		// Exposed for unit testing: parses a content server directory record.
		static bool ParseCdnServer(const std::vector<std::uint8_t>& data, CdnServer& server);

	private:
		// Calls a Steam unified messaging service method.
		bool CallServiceMethod(
			const std::string& service,
			const std::string& method,
			const std::vector<std::uint8_t>& requestBody,
			std::vector<std::uint8_t>& responseBody,
			std::string* error);

		struct Impl;
		std::unique_ptr<Impl> m_impl;
		std::uint32_t m_heartbeatIntervalMs = 0;
		std::uint64_t m_steamId = 0;
		std::uint32_t m_clientSessionId = 0;
		std::uint32_t m_cellId = 0;
	};

	// Runs the full CM handshake and depot key acquisition.
	// Returns true on success; on failure, `error` contains a description.
	bool RunCmClient(IByteStream& stream,
	                 const CmClientConfig& config,
	                 CmClientResult& result,
	                 std::string* error);

} // namespace NS::Steam
