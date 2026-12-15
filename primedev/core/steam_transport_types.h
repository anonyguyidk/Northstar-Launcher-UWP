#pragma once

// Shared value types for the native Steam depot transport.
//
// These types intentionally avoid Windows/WinRT includes so the protocol
// pieces (CM client, manifest parser, chunk transformer) can be unit tested
// on the host toolchain.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace NS::Steam
{
	// Steam protocol message identifiers used by the depot transport.
	namespace EMsg
	{
		inline constexpr std::uint32_t kMulti = 1;
		inline constexpr std::uint32_t kServiceMethodResponse = 147;
		inline constexpr std::uint32_t kServiceMethodCallFromClient = 151;
		inline constexpr std::uint32_t kClientLogOnResponse = 751;
		inline constexpr std::uint32_t kClientHeartBeat = 703;
		inline constexpr std::uint32_t kChannelEncryptRequest = 1303;
		inline constexpr std::uint32_t kChannelEncryptResponse = 1304;
		inline constexpr std::uint32_t kChannelEncryptResult = 1305;
		inline constexpr std::uint32_t kClientGetDepotDecryptionKey = 5438;
		inline constexpr std::uint32_t kClientGetDepotDecryptionKeyResponse = 5439;
		inline constexpr std::uint32_t kClientLogon = 5514;
		inline constexpr std::uint32_t kClientPICSProductInfoRequest = 8903;
		inline constexpr std::uint32_t kClientPICSProductInfoResponse = 8904;
		inline constexpr std::uint32_t kClientPICSAccessTokenRequest = 8905;
		inline constexpr std::uint32_t kClientPICSAccessTokenResponse = 8906;
	} // namespace EMsg

	// Steam EResult values referenced by the transport.
	namespace EResult
	{
		inline constexpr std::int32_t kInvalid = 2;
		inline constexpr std::int32_t kOK = 1;
		inline constexpr std::int32_t kAccessDenied = 15;
		inline constexpr std::int32_t kLimitExceeded = 25;
		inline constexpr std::int32_t kServiceUnavailable = 32;
		inline constexpr std::int32_t kTimeout = 69;
		inline constexpr std::int32_t kNoConnection = 72;
		inline constexpr std::int32_t kServiceReadFailure = 74;
	} // namespace EResult

	// A single Steam protobuf message, split into its header and body.
	struct SteamMessage
	{
		std::uint32_t msgType = 0;
		// Protobuf header fields (CMsgProtoBufHeader).
		std::uint64_t steamId = 0;
		std::uint32_t clientSessionId = 0;
		std::uint32_t routingAppId = 0;
		std::uint64_t jobIdSource = 0xFFFFFFFFFFFFFFFFull;
		std::uint64_t jobIdTarget = 0xFFFFFFFFFFFFFFFFull;
		std::int32_t eResult = 0;
		std::string errorMessage;
		// Message body (protobuf encoded).
		std::vector<std::uint8_t> body;
	};

	// A parsed Steam protobuf message with header already separated.
	struct SteamEnvelope
	{
		std::uint32_t msgType = 0;
		std::uint64_t steamId = 0;
		std::uint32_t clientSessionId = 0;
		std::uint32_t routingAppId = 0;
		std::uint64_t jobIdSource = 0xFFFFFFFFFFFFFFFFull;
		std::uint64_t jobIdTarget = 0xFFFFFFFFFFFFFFFFull;
		std::int32_t eResult = 0;
		std::string errorMessage;
		std::vector<std::uint8_t> body;
	};

	// A parsed service-method response (EMsg 147).
	struct ServiceResponse
	{
		std::int32_t eResult = 0;
		std::string errorMessage;
		// Protobuf payload of the service response body.
		std::vector<std::uint8_t> body;
	};

	// Progress callback used by the CDN client while downloading bytes.
	using ByteProgressCallback = std::function<void(std::uint64_t bytesReceived, std::uint64_t totalBytes)>;

	// A CDN server record as returned by the content server directory.
	struct CdnServer
	{
		std::string host;
		std::string vhost;
		std::uint32_t cellId = 0;
		std::uint32_t load = 0;
		std::uint32_t weightedLoad = 0;
		std::string type;
		bool httpsSupport = true;
	};

	// The manifest request code + auth token needed to fetch CDN content.
	struct CdnAuth
	{
		std::uint64_t manifestRequestCode = 0;
		std::string token;
	};

	// Result of a depot key lookup.
	struct DepotKeyResult
	{
		std::int32_t eResult = 0;
		// 32 raw bytes, used directly as the AES-256 depot key.
		std::vector<std::uint8_t> key;
	};

	// A single depot in the PICS product info response.
	struct DepotInfo
	{
		std::uint32_t depotId = 0;
		std::uint32_t maxSize = 0;
		std::uint64_t manifestId = 0;
		std::string name;
		std::string osList;
	};

	// The subset of PICS product info used by the depot transport.
	struct ProductInfo
	{
		std::uint32_t appId = 0;
		std::string name;
		std::vector<DepotInfo> depots;
	};
} // namespace NS::Steam
