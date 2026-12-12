#pragma once

// HTTP client for the Steam content delivery network.
//
// Uses Windows.Web.Http on Windows (AppContainer safe) and libcurl on the
// host so the URL construction and response handling can be unit tested.

#include "steam_transport_types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace NS::Steam
{
	// Abstraction over HTTP so the CDN client can be unit tested with mocked
	// responses.
	class IHttpClient
	{
	public:
		virtual ~IHttpClient() = default;

		struct Response
		{
			bool success = false;
			std::int32_t statusCode = 0;
			std::string body;
			std::string errorMessage;
		};

		// Performs a GET request. `headers` are added to the request.
		virtual Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) = 0;
	};

	// Factory for the platform HTTP client.
	using HttpClientFactory = std::function<std::unique_ptr<IHttpClient>()>;

	// Configuration for the CDN client.
	struct CdnClientConfig
	{
		// The CDN host / vhost used for the request URLs.
		std::string host;
		// The "vhost" used in the request URLs (usually the same as host).
		std::string vhost;
		std::uint32_t appId = 0;
		std::uint32_t depotId = 0;
		// The manifest request code obtained from the content server directory.
		std::uint64_t manifestRequestCode = 0;
		// The CDN auth token (may be empty).
		std::string authToken;
		// Overrides the default HTTP client (used by tests).
		HttpClientFactory httpClientFactory;
	};

	// Steam CDN client.
	class SteamCdnClient
	{
	public:
		SteamCdnClient();
		~SteamCdnClient();

		SteamCdnClient(const SteamCdnClient&) = delete;
		SteamCdnClient& operator=(const SteamCdnClient&) = delete;

		// Configures the client. Must be called before any request.
		bool Configure(const CdnClientConfig& config, std::string* error);

		// Builds the manifest URL for the given manifest id.
		std::string BuildManifestUrl(std::uint64_t manifestGid) const;

		// Builds the chunk URL for the given SHA-1 chunk id.
		std::string BuildChunkUrl(const std::uint8_t* sha, std::size_t size) const;

		// Downloads the depot manifest.
		bool DownloadManifest(std::uint64_t manifestGid, std::vector<std::uint8_t>& manifest, std::string* error);

		// Downloads a single chunk.
		bool DownloadChunk(const std::uint8_t* sha, std::size_t size, std::vector<std::uint8_t>& chunk, std::string* error);

		// The vhost used for requests.
		const std::string& VHost() const { return m_config.vhost; }

		// Creates the platform HTTP client. On Windows this uses
		// Windows.Web.Http; elsewhere it uses libcurl when available.
		static std::unique_ptr<IHttpClient> CreatePlatformHttpClient(std::string* error);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_impl;
		CdnClientConfig m_config;
	};
} // namespace NS::Steam
