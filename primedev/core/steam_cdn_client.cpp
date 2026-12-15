#include "steam_cdn_client.h"

#include "steam_manifest_parser.h"

#include <cstdio>

namespace NS::Steam
{
	struct SteamCdnClient::Impl
	{
		std::unique_ptr<IHttpClient> httpClient;
	};

	namespace
	{
		std::string AppendAuthToken(std::string url, const std::string& token)
		{
			// SteamKit passes the CDN-issued token as the raw URL query string.
			if (!token.empty())
			{
				url += "?";
				url += token;
			}
			return url;
		}
	}

	SteamCdnClient::SteamCdnClient()
		: m_impl(std::make_unique<Impl>())
	{
	}

	SteamCdnClient::~SteamCdnClient() = default;

	bool SteamCdnClient::Configure(const CdnClientConfig& config, std::string* error)
	{
		m_config = config;
		if (m_config.vhost.empty())
			m_config.vhost = m_config.host;
		if (m_config.vhost.empty())
		{
			if (error)
				*error = "The CDN client requires a host";
			return false;
		}

		if (m_config.httpClientFactory)
		{
			m_impl->httpClient = m_config.httpClientFactory();
		}
		else
		{
			m_impl->httpClient = CreatePlatformHttpClient(error);
		}
		if (!m_impl->httpClient)
		{
			if (error && error->empty())
				*error = "Failed to create the HTTP client";
			return false;
		}
		return true;
	}

	std::string SteamCdnClient::BuildManifestUrl(std::uint64_t manifestGid) const
	{
		std::string url = "https://" + m_config.vhost + "/depot/" + std::to_string(m_config.depotId) + "/manifest/" +
			std::to_string(manifestGid) + "/5";
		if (m_config.manifestRequestCode != 0)
			url += "/" + std::to_string(m_config.manifestRequestCode);
		return AppendAuthToken(std::move(url), m_config.authToken);
	}

	std::string SteamCdnClient::BuildChunkUrl(const std::uint8_t* sha, std::size_t size) const
	{
		std::string url = "https://" + m_config.vhost + "/depot/" + std::to_string(m_config.depotId) + "/chunk/" +
			ManifestParser::ChunkShaToHex(sha, size);
		return AppendAuthToken(std::move(url), m_config.authToken);
	}

	bool SteamCdnClient::DownloadManifest(std::uint64_t manifestGid, std::vector<std::uint8_t>& manifest, std::string* error)
	{
		if (!m_impl->httpClient)
		{
			if (error)
				*error = "The CDN client is not configured";
			return false;
		}

		const std::string url = BuildManifestUrl(manifestGid);
		const IHttpClient::Response response = m_impl->httpClient->Get(url, {});
		if (!response.success)
		{
			if (error)
				*error = "Failed to download the depot manifest: " + response.errorMessage;
			return false;
		}
		if (response.statusCode != 200)
		{
			if (error)
				*error = "The Steam CDN returned HTTP " + std::to_string(response.statusCode) + " for the depot manifest";
			return false;
		}

		manifest.assign(response.body.begin(), response.body.end());
		return true;
	}

	bool SteamCdnClient::DownloadChunk(const std::uint8_t* sha, std::size_t size, std::vector<std::uint8_t>& chunk, std::string* error)
	{
		if (!m_impl->httpClient)
		{
			if (error)
				*error = "The CDN client is not configured";
			return false;
		}
		if (!sha || size != 20)
		{
			if (error)
				*error = "Invalid depot chunk id";
			return false;
		}

		const std::string url = BuildChunkUrl(sha, size);
		const IHttpClient::Response response = m_impl->httpClient->Get(url, {});
		if (!response.success)
		{
			if (error)
				*error = "Failed to download a depot chunk: " + response.errorMessage;
			return false;
		}
		if (response.statusCode != 200)
		{
			if (error)
				*error = "The Steam CDN returned HTTP " + std::to_string(response.statusCode) + " for a depot chunk";
			return false;
		}

		chunk.assign(response.body.begin(), response.body.end());
		return true;
	}

} // namespace NS::Steam
