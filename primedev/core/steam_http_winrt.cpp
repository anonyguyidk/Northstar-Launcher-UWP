// Windows.Web.Http backed HTTP client for the Steam CDN.
//
// Windows.Web.Http is AppContainer safe and is the only HTTP stack the
// packaged UWP build may use. This file is only compiled on Windows.

#include "steam_cdn_client.h"

#if defined(_WIN32)

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Web.Http.h>
#include <winrt/Windows.Web.Http.Headers.h>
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
					winrt::Windows::Web::Http::HttpClient client;
					// HttpRequestMessage takes HttpMethod and Uri
					winrt::Windows::Foundation::Uri uri {winrt::to_hstring(url)};
					auto request = winrt::Windows::Web::Http::HttpRequestMessage(winrt::Windows::Web::Http::HttpMethod::Get(), uri);

					for (const auto& header : headers)
						request.Headers().Append(winrt::to_hstring(header.first), winrt::to_hstring(header.second));

					// Use SendRequestAsync with HttpRequestMessage (allows custom headers)
					const auto result = client.SendRequestAsync(request).get();
					response.statusCode = static_cast<std::int32_t>(result.StatusCode());
					response.success = result.IsSuccessStatusCode();

					if (response.success)
					{
						// Use ReadAsBufferAsync to safely handle binary content
						// (ReadAsStringAsync may corrupt non-UTF8 binary data)
						const auto buffer = result.Content().ReadAsBufferAsync().get();
						if (buffer && buffer.Length() > 0)
						{
							auto dataReader = winrt::Windows::Storage::Streams::DataReader::FromBuffer(buffer);
							std::vector<std::uint8_t> bytes(buffer.Length());
							dataReader.ReadBytes(bytes);
							response.body.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
						}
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
