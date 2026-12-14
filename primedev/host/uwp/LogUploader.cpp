#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

#include "LogUploader.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.Filters.h>
#include <winrt/Windows.Web.Http.Headers.h>
#include <winrt/Windows.Web.Http.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

namespace northstar::uwp
{
	namespace
	{
		using namespace std::chrono_literals;
		constexpr auto kRequestTimeout = 4s;
		constexpr auto kPollInterval = 50ms;
		constexpr std::size_t kMaxQueuedPayloadBytes = 16U * 1024U;
		constexpr std::size_t kMaxUploadsPerRun = 4;
		constexpr std::size_t kMaxQueuedFiles = 64; // Cap total queued diagnostics

		struct DiagnosticState
		{
			std::mutex mutex;
			DiagnosticSummary summary;
			std::chrono::steady_clock::time_point started;
			bool dirty = false;
		};

		DiagnosticState g_diagnostics;
		std::atomic<bool> g_uploadRunning {false};
		std::atomic<uint64_t> g_queueSequence {0};

		std::filesystem::path QueueDirectory()
		{
			const auto folder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
			return std::filesystem::path(std::wstring(folder.Path().c_str(), folder.Path().size())) / L"pending_log_uploads";
		}

		bool WritePayloadAtomically(const std::filesystem::path& path, std::string_view payload)
		{
			try
			{
				std::error_code error;
				std::filesystem::create_directories(path.parent_path(), error);
				if (error)
					return false;
				std::filesystem::path temporary = path;
				temporary += L".tmp";
				{
					std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
					if (!output || !output.write(payload.data(), static_cast<std::streamsize>(payload.size())).flush())
						return false;
				}
				std::filesystem::rename(temporary, path, error);
				if (error)
				{
					std::filesystem::remove(temporary, error);
					return false;
				}
				return true;
			}
			catch (...)
			{
				return false;
			}
		}

		void QueueCurrentSummary()
		{
			DiagnosticSummary snapshot;
			{
				std::lock_guard lock(g_diagnostics.mutex);
				if (!g_diagnostics.dirty)
					return;
				snapshot = g_diagnostics.summary;
				if (snapshot.breadcrumbs.size() > kMaxDiagnosticBreadcrumbs)
					snapshot.breadcrumbs.resize(kMaxDiagnosticBreadcrumbs);
				g_diagnostics.dirty = false;
			}

			// Check queue cap before adding
			std::error_code error;
			const auto directory = QueueDirectory();
			if (std::filesystem::exists(directory, error) && !error)
			{
				std::size_t existingCount = 0;
				for (const auto& entry : std::filesystem::directory_iterator(directory, error))
				{
					if (error) break;
					if (entry.is_regular_file(error) && !error && entry.path().extension() == L".json")
						++existingCount;
				}
				if (existingCount >= kMaxQueuedFiles)
					return; // Drop new summary if queue is full
			}

			const auto now =
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
			const uint64_t sequence = g_queueSequence.fetch_add(1, std::memory_order_relaxed) + 1;
			const std::string id = std::to_string(now) + "-" + std::to_string(sequence);
			const std::filesystem::path path = QueueDirectory() / (id + ".json");
			const std::string payload = BuildOpenClawHookPayload(snapshot, {});
			// Agent ID is applied at send time so queued diagnostics remain useful
			// if routing configuration changes between retries.
			if (!WritePayloadAtomically(path, payload))
			{
				std::lock_guard lock(g_diagnostics.mutex);
				g_diagnostics.dirty = true;
			}
		}

		// Post result returned via out parameters for WinRT compatibility
		struct PostResult
		{
			bool success = false;
			unsigned status = 0;
		};

		winrt::Windows::Foundation::IAsyncOperation<bool>
		PostPayloadAsync(std::string payload, LogUploadSettings settings, std::string idempotencyKey, PostResult& result)
		{
			using winrt::Windows::Foundation::AsyncStatus;
			using winrt::Windows::Foundation::Uri;
			using winrt::Windows::Storage::Streams::UnicodeEncoding;
			using winrt::Windows::Web::Http::HttpClient;
			using winrt::Windows::Web::Http::HttpCompletionOption;
			using winrt::Windows::Web::Http::HttpMethod;
			using winrt::Windows::Web::Http::HttpRequestMessage;
			using winrt::Windows::Web::Http::HttpStringContent;
			using winrt::Windows::Web::Http::Filters::HttpBaseProtocolFilter;
			using winrt::Windows::Web::Http::Filters::HttpCacheReadBehavior;
			using winrt::Windows::Web::Http::Filters::HttpCacheWriteBehavior;
			using winrt::Windows::Web::Http::Headers::HttpCredentialsHeaderValue;

			try
			{
				result.success = false;
				result.status = 0;
				HttpBaseProtocolFilter filter;
				filter.AllowUI(false);
				filter.CacheControl().ReadBehavior(HttpCacheReadBehavior::NoCache);
				filter.CacheControl().WriteBehavior(HttpCacheWriteBehavior::NoCache);
				HttpClient client(filter);
				client.DefaultRequestHeaders().UserAgent().TryParseAdd(L"NorthstarUwpHost/1.0");

				HttpRequestMessage request(HttpMethod::Post(), Uri(winrt::to_hstring(settings.webhookUrl)));
				request.Headers().Authorization(HttpCredentialsHeaderValue(L"Bearer", winrt::to_hstring(settings.bearerToken)));
				request.Headers().TryAppendWithoutValidation(L"Idempotency-Key", winrt::to_hstring(idempotencyKey));
				request.Content(HttpStringContent(winrt::to_hstring(payload), UnicodeEncoding::Utf8, L"application/json"));

				auto operation = client.SendRequestAsync(request, HttpCompletionOption::ResponseHeadersRead);
				const auto deadline = std::chrono::steady_clock::now() + kRequestTimeout;
				while (operation.Status() == AsyncStatus::Started && std::chrono::steady_clock::now() < deadline)
					co_await winrt::resume_after(kPollInterval);
				if (operation.Status() == AsyncStatus::Started)
				{
					operation.Cancel();
					result.success = false;
					result.status = 0;
					co_return false;
				}

				const auto response = operation.GetResults();
				result.status = static_cast<unsigned>(response.StatusCode());
				result.success = response.IsSuccessStatusCode();
			}
			catch (...)
			{
				// DNS, TLS, timeout, cancellation and AppContainer network errors
				// are all non-fatal and leave the durable queue untouched.
			}
			co_return result.success;
		}

		winrt::fire_and_forget UploadPendingAsync(LogUploadSettings settings)
		{
			co_await winrt::resume_background();
			try
			{
				QueueCurrentSummary();
				if (!IsLogUploadConfigured(settings))
				{
					g_uploadRunning.store(false, std::memory_order_release);
					co_return;
				}

				std::vector<std::filesystem::path> pending;
				std::error_code error;
				const auto directory = QueueDirectory();
				if (std::filesystem::exists(directory, error) && !error)
				{
					for (const auto& entry : std::filesystem::directory_iterator(directory, error))
					{
						if (error)
							break;
						if (entry.is_regular_file(error) && !error && entry.path().extension() == L".json")
							pending.push_back(entry.path());
					}
				}
				std::sort(pending.begin(), pending.end());
				if (pending.size() > kMaxUploadsPerRun)
					pending.resize(kMaxUploadsPerRun);

				for (const auto& path : pending)
				{
					if (std::filesystem::file_size(path, error) > kMaxQueuedPayloadBytes || error)
						continue;
					std::ifstream input(path, std::ios::binary);
					std::string payload((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
					if (payload.empty() || payload.size() > kMaxQueuedPayloadBytes)
						continue;

					// Rebuild only the routing field; the durable message is unchanged.
					// Current payloads omit agentId when the placeholder is still set.
					if (!settings.agentId.empty() && !IsPlaceholder(settings.agentId) && payload.find("\"agentId\"") == std::string::npos)
						payload.insert(payload.size() - 1, ",\"agentId\":\"" + JsonEscape(settings.agentId) + "\"");

					PostResult result;
					const bool ok = co_await PostPayloadAsync(payload, settings, path.stem().string(), result);
					if (ok)
						std::filesystem::remove(path, error);
				}
			}
			catch (...)
			{
				// Uploads must never terminate the launcher or affect game startup.
			}
			g_uploadRunning.store(false, std::memory_order_release);
		}
	} // namespace

	void BeginDiagnosticSession(bool coldLaunch, std::optional<uint64_t> previousTotalMs) noexcept
	{
		try
		{
			std::lock_guard lock(g_diagnostics.mutex);
			g_diagnostics.summary = {};
			g_diagnostics.summary.coldLaunch = coldLaunch;
			g_diagnostics.summary.previousTotalMs = previousTotalMs;
			g_diagnostics.started = std::chrono::steady_clock::now();
			g_diagnostics.dirty = false;
		}
		catch (...)
		{
		}
	}

	void RecordDiagnosticBreadcrumb(std::string_view stage, std::string_view detail) noexcept
	{
		try
		{
			std::lock_guard lock(g_diagnostics.mutex);
			if (g_diagnostics.summary.breadcrumbs.size() >= kMaxDiagnosticBreadcrumbs)
				return;
			DiagnosticBreadcrumb breadcrumb;
			breadcrumb.elapsedMs = static_cast<uint64_t>(
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_diagnostics.started).count());
			breadcrumb.stage = stage.substr(0, 64);
			breadcrumb.detail = detail.substr(0, 512);
			g_diagnostics.summary.breadcrumbs.push_back(std::move(breadcrumb));
			g_diagnostics.dirty = true;
		}
		catch (...)
		{
		}
	}

	void CompleteDiagnosticSession() noexcept
	{
		try
		{
			std::lock_guard lock(g_diagnostics.mutex);
			g_diagnostics.summary.totalMs = static_cast<uint64_t>(
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_diagnostics.started).count());
			g_diagnostics.dirty = true;
		}
		catch (...)
		{
		}
	}

	void StartBackgroundLogUpload(LogUploadSettings settings) noexcept
	{
		bool expected = false;
		if (!g_uploadRunning.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
			return;
		try
		{
			UploadPendingAsync(std::move(settings));
		}
		catch (...)
		{
			g_uploadRunning.store(false, std::memory_order_release);
		}
	}
} // namespace northstar::uwp

#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER
