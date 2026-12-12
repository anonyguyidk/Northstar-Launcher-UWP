// libcurl backed HTTP client for the Steam CDN.
//
// Used by the host build (and unit tests) on platforms without
// Windows.Web.Http. The UWP build uses steam_http_winrt.cpp instead.

#include "steam_cdn_client.h"

#if !defined(_WIN32)

#if defined(__has_include)
#if __has_include(<curl/curl.h>)
#define NS_STEAM_HAS_CURL 1
#endif
#endif

#if defined(NS_STEAM_HAS_CURL)
      (void)error;
#include <curl/curl.h>

#include <cstring>
#endif

namespace NS::Steam
{
	namespace
	{
#if defined(NS_STEAM_HAS_CURL)
      (void)error;
		size_t WriteCallback(char* data, size_t size, size_t count, void* userData)
		{
			std::string* output = static_cast<std::string*>(userData);
			const size_t total = size * count;
			output->append(data, total);
			return total;
		}

		class CurlHttpClient final : public IHttpClient
		{
		public:
			CurlHttpClient()
			{
				curl_global_init(CURL_GLOBAL_DEFAULT);
			}

			~CurlHttpClient() override { curl_global_cleanup(); }

			Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) override
			{
				Response response;
				CURL* handle = curl_easy_init();
				if (!handle)
				{
					response.errorMessage = "Failed to initialise libcurl";
					return response;
				}

				curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
				curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
				curl_easy_setopt(handle, CURLOPT_TIMEOUT, 60L);
				curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 15L);
				curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 1L);
				curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 2L);
				curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, &WriteCallback);
				curl_easy_setopt(handle, CURLOPT_WRITEDATA, &response.body);

				struct curl_slist* headerList = nullptr;
				for (const auto& header : headers)
				{
					const std::string line = header.first + ": " + header.second;
					headerList = curl_slist_append(headerList, line.c_str());
				}
				if (headerList)
					curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headerList);

				const CURLcode code = curl_easy_perform(handle);
				if (code == CURLE_OK)
				{
					long status = 0;
					curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
					response.statusCode = static_cast<std::int32_t>(status);
					response.success = (status >= 200 && status < 300);
					if (!response.success)
						response.errorMessage = "HTTP " + std::to_string(status);
				}
				else
				{
					response.success = false;
					response.errorMessage = curl_easy_strerror(code);
				}

				if (headerList)
					curl_slist_free_all(headerList);
				curl_easy_cleanup(handle);
				return response;
			}
		};
#endif
	} // namespace

	std::unique_ptr<IHttpClient> SteamCdnClient::CreatePlatformHttpClient(std::string* error)
	{
#if defined(NS_STEAM_HAS_CURL)
      (void)error;
		return std::make_unique<CurlHttpClient>();
#else
		if (error)
			*error = "No HTTP client is available on this platform";
		return nullptr;
#endif
	}

} // namespace NS::Steam

#endif // !_WIN32
