#pragma once

// Orchestrates the native Steam depot download transport.
//
// The transport is deliberately platform independent: it only depends on the
// SteamCmClient / SteamCdnClient seams so the whole flow can be exercised
// with mocked CM and CDN responses in unit tests.

#include "steam_cdn_client.h"
#include "steam_cm_client.h"
#include "steam_manifest_parser.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace NS::Steam
{
	// Configuration for a depot transport session.
	struct DepotTransportConfig
	{
		std::uint32_t appId = 0;
		std::uint32_t depotId = 0;
		// The Steam account name used for the logon request.
		std::string accountName;
		// The stored refresh token. Never logged or persisted.
		std::string refreshToken;
		// An optional pre-supplied depot key (32 raw bytes, hex encoded).
		// When empty the key is requested from the CM.
		std::string depotKeyHex;
		// The directory the depot files are written to.
		std::string targetDirectory;
		// Maximum number of concurrent chunk downloads.
		std::uint32_t maxWorkers = 4;
		// Overrides the CM byte stream (unit tests).
		ByteStreamFactory streamFactory;
		// Optional fixed session key shared with an encrypted mock CM.
		// Production callers must leave this empty.
		std::vector<std::uint8_t> sessionKeyForTesting;
		// Optional machine identifier (persistent, opaque bytes).
		std::vector<std::uint8_t> machineId;
		// Optional human-readable machine name.
		std::string machineName;
		// Overrides the CDN HTTP client (unit tests).
		HttpClientFactory httpClientFactory;
	};

	// Progress reported while the transport runs.
	struct DepotTransportProgress
	{
		std::uint64_t bytesDownloaded = 0;
		std::uint64_t totalBytes = 0;
		std::uint64_t chunksCompleted = 0;
		std::uint64_t totalChunks = 0;
		std::uint32_t activeWorkers = 0;
	};

	// Callbacks used by the transport.
	using TransportProgressCallback = std::function<void(const DepotTransportProgress&)>;
	using TransportLogCallback = std::function<void(const std::string& message)>;

	// The result of a completed depot transfer.
	struct DepotTransportResult
	{
		std::uint64_t bytesDownloaded = 0;
		std::uint64_t filesWritten = 0;
		std::uint64_t chunksDownloaded = 0;
		std::uint64_t manifestGid = 0;
	};

	// Native Steam depot download transport.
	class DepotTransport
	{
	public:
		DepotTransport();
		~DepotTransport();

		DepotTransport(const DepotTransport&) = delete;
		DepotTransport& operator=(const DepotTransport&) = delete;

		// Sets the progress/log callbacks.
		void SetProgressCallback(TransportProgressCallback callback);
		void SetLogCallback(TransportLogCallback callback);

		// Runs the full acquisition: connect, log on, PICS, depot key,
		// manifest, chunks, file write.
		bool Run(const DepotTransportConfig& config, DepotTransportResult& result, std::string* error);

		// Requests cancellation. The transport aborts at the next safe
		// checkpoint (between chunks).
		void Cancel();
		bool IsCancelled() const;

		// Requests pause. The transport stops accepting new chunks at the
		// next checkpoint (between chunks).
		void Pause();
		void Resume();
		bool IsPaused() const;

	private:
		struct Impl;
		std::unique_ptr<Impl> m_impl;
	};
} // namespace NS::Steam
