// Windows.Web.Http backed HTTP client for the Steam CDN.
//
// Windows.Web.Http is AppContainer safe and is the only HTTP stack the
// packaged UWP build may use. This file is only compiled on Windows.

#include "steam_cdn_client.h"

#if defined(_WIN32)

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.Http.h>
#include <winrt/Windows.Storage.Streams.h>

#include <cstring>

namespace NS::Steam
{
	namespace
	{
		class WinRtHttpClient final : public IHttpClient
		{
		public:
			Response Get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers) override
			{
				Response response;
				try
				{
					winrt::Windows::Networking::Http::HttpClient client;
					auto request = winrt::Windows::Networking::Http::HttpRequestMessage(
						winrt::Windows::Networking::Http::HttpMethod::Get(), winrt::to_hstring(url));

					for (const auto& header : headers)
						request.Headers().TryAddWithoutValidation(winrt::to_hstring(header.first), winrt::to_hstring(header.second));

					const auto result = client.SendAsync(request).get();
					response.statusCode = static_cast<std::int32_t>(result.StatusCode());
					response.success = result.IsSuccessStatusCode();

					if (response.success)
					{
						const auto body = result.Content().ReadAsStringAsync().get();
						response.body = winrt::to_string(body);
					}
					else
					{
						response.errorMessage = "HTTP " + std::to_string(response.statusCode);
					}
				}
				catch (const winrt::hresult_error& e)
				{
					response.success = false;
					response.errorMessage = winrt::to_string(e.message());
				}
				catch (const std::exception& e)
				{
					response.success = false;
					response.errorMessage = e.what();
				}
				catch (...)
				{
					response.success = false;
					response.errorMessage = "Unknown HTTP failure";
				}
				return response;
			}
		};
	} // namespace

	std::unique_ptr<IHttpClient> SteamCdnClient::CreatePlatformHttpClient(std::string* /*error*/)
	{
		return std::make_unique<WinRtHttpClient>();
	}

} // namespace NS::Steam

#endif // _WIN32
