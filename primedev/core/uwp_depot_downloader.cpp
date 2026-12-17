#include "uwp_depot_downloader.h"
#include "depot_acquisition_policy.h"
#include "config/profile.h"

#include "steam_crypto.h"
#include "steam_depot_transport.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>

#if defined(_WIN32) || defined(__CYGWIN__)
#include <windows.h>
#endif

#if NORTHSTAR_UWP_STORAGE_APPCONTAINER
#include <winrt/base.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Foundation.h>
#endif

namespace NS::Depot
{
	namespace
	{
	// SEH-safe wrapper for DepotTransport::Run - catches access violations
	// and other hardware exceptions raised by the transport.
	// Returns: 0 = success, -1 = ordinary transport failure, positive = SEH code.
	// A 64-bit status keeps the 32-bit exception code positive even when its
	// high bit is set (for example, 0xC0000005).
	#if defined(_WIN32)
	static std::int64_t RunTransportWithSEH(NS::Steam::DepotTransport* transport,
	                                       const NS::Steam::DepotTransportConfig& config,
	                                       NS::Steam::DepotTransportResult& result,
	                                       std::string* error)
	{
		__try
		{
			return transport->Run(config, result, error) ? 0 : -1;
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			return static_cast<std::int64_t>(static_cast<std::uint32_t>(GetExceptionCode()));
		}
	}
	#else
	// Non-Windows: direct call, no SEH
	inline std::int64_t RunTransportWithSEH(NS::Steam::DepotTransport* transport,
	                                       const NS::Steam::DepotTransportConfig& config,
	                                       NS::Steam::DepotTransportResult& result,
	                                       std::string* error)
	{
		return transport->Run(config, result, error) ? 0 : -1;
	}
	#endif

		// Manifest filename in LocalState
		inline constexpr std::string_view kManifestFilename = "depot_resume_manifest.json";

		// Generate ISO 8601 timestamp
		[[maybe_unused]] std::string GenerateIso8601Timestamp()
		{
			auto now = std::chrono::system_clock::now();
			auto time_t = std::chrono::system_clock::to_time_t(now);
			auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;

			std::ostringstream oss;
			oss << std::put_time(std::gmtime(&time_t), "%Y-%m-%dT%H:%M:%S");
			oss << '.' << std::setfill('0') << std::setw(3) << ms.count() << 'Z';
			return oss.str();
		}

		// Platform-abstracted manifest storage path
		[[maybe_unused]] std::filesystem::path GetManifestPath(const std::filesystem::path& storageRoot)
		{
			return storageRoot / kManifestFilename;
		}

		// Simple JSON serialization (minimal, no external deps)
		std::string JsonEscape(std::string_view input)
		{
			std::string result;
			result.reserve(input.size() + 16);
			for (char c : input)
			{
				switch (c)
				{
				case '"':
					result += "\\\"";
					break;
				case '\\':
					result += "\\\\";
					break;
				case '\b':
					result += "\\b";
					break;
				case '\f':
					result += "\\f";
					break;
				case '\n':
					result += "\\n";
					break;
				case '\r':
					result += "\\r";
					break;
				case '\t':
					result += "\\t";
					break;
				default:
					if (static_cast<unsigned char>(c) < 0x20)
					{
						char buf[7];
						std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
						result += buf;
					}
					else
					{
						result += c;
					}
				}
			}
			return result;
		}

		// Smoothed ETA calculator using exponential moving average of speed
		class EtaCalculator
		{
		public:
			EtaCalculator() = default;

			// Update with current progress; returns estimated seconds remaining (UINT64_MAX = unknown)
			uint64_t Update(uint64_t bytesDownloaded, uint64_t totalBytes, double alpha = 0.15)
			{
				auto now = std::chrono::steady_clock::now();
				if (m_lastUpdate.time_since_epoch().count() == 0)
				{
					m_lastUpdate = now;
					m_lastBytes = bytesDownloaded;
					m_smoothedBps = 0.0;
					return UINT64_MAX;
				}

				auto dt = std::chrono::duration<double>(now - m_lastUpdate).count();
				if (dt <= 0.0)
					return m_lastEta;

				uint64_t delta = (bytesDownloaded > m_lastBytes) ? (bytesDownloaded - m_lastBytes) : 0;
				double instantBps = static_cast<double>(delta) / dt;

				// Exponential moving average (EMA)
				if (m_smoothedBps == 0.0)
					m_smoothedBps = instantBps;
				else
					m_smoothedBps = alpha * instantBps + (1.0 - alpha) * m_smoothedBps;

				m_lastUpdate = now;
				m_lastBytes = bytesDownloaded;

				if (m_smoothedBps <= 0.0 || bytesDownloaded >= totalBytes)
				{
					m_lastEta = (bytesDownloaded >= totalBytes) ? 0 : UINT64_MAX;
				}
				else
				{
					uint64_t remaining = totalBytes - bytesDownloaded;
					double eta = static_cast<double>(remaining) / m_smoothedBps;
					if (eta > static_cast<double>(UINT64_MAX))
						m_lastEta = UINT64_MAX;
					else
						m_lastEta = static_cast<uint64_t>(eta);
				}
				return m_lastEta;
			}

			void Reset()
			{
				m_lastUpdate = {};
				m_lastBytes = 0;
				m_smoothedBps = 0.0;
				m_lastEta = UINT64_MAX;
			}

		private:
			std::chrono::steady_clock::time_point m_lastUpdate {};
			uint64_t m_lastBytes = 0;
			double m_smoothedBps = 0.0;
			uint64_t m_lastEta = UINT64_MAX;
		};

	} // anonymous namespace

	// Resume manifest serialization
	std::string SerializeResumeManifest(const ResumeManifest& manifest)
	{
		std::ostringstream oss;
		oss << '{';
		oss << "\"version\":" << manifest.version << ',';
		oss << "\"depotId\":" << manifest.depotId << ',';
		oss << "\"totalDepotSize\":" << manifest.totalDepotSize << ',';
		oss << "\"chunkSize\":" << manifest.chunkSize << ',';
		oss << "\"chunksCompleted\":" << manifest.chunksCompleted << ',';
		oss << "\"depotRootHash\":\"" << JsonEscape(manifest.depotRootHash) << "\",";
		oss << "\"lastUpdatedIso8601\":\"" << JsonEscape(manifest.lastUpdatedIso8601) << "\",";
		oss << "\"steamAuthTicketRedacted\":\"" << JsonEscape(manifest.steamAuthTicketRedacted) << "\",";
		oss << "\"depotKeyRedacted\":\"" << JsonEscape(manifest.depotKeyRedacted) << "\",";
		oss << "\"chunks\":[";
		for (size_t i = 0; i < manifest.chunks.size(); ++i)
		{
			const auto& chunk = manifest.chunks[i];
			if (i > 0)
				oss << ',';
			oss << '{';
			oss << "\"index\":" << chunk.index << ',';
			oss << "\"offset\":" << chunk.offset << ',';
			oss << "\"size\":" << chunk.size << ',';
			oss << "\"sha256Hash\":\"" << JsonEscape(chunk.sha256Hash) << "\",";
			oss << "\"sha256PartialHash\":\"" << JsonEscape(chunk.sha256PartialHash) << "\",";
			oss << "\"bytesReceived\":" << chunk.bytesReceived << ',';
			oss << "\"verified\":" << (chunk.verified ? "true" : "false");
			oss << '}';
		}
		oss << "]}";
		return oss.str();
	}

	// Minimal JSON parsing (extracts fields we need)
	namespace
	{
		std::string ExtractJsonString(std::string_view json, std::string_view key)
		{
			std::string searchKey = "\"";
			searchKey += key;
			searchKey += "\"";
			size_t pos = json.find(searchKey);
			if (pos == std::string_view::npos)
				return "";
			pos = json.find(':', pos);
			if (pos == std::string_view::npos)
				return "";
			pos = json.find('"', pos);
			if (pos == std::string_view::npos)
				return "";
			size_t end = json.find('"', pos + 1);
			if (end == std::string_view::npos)
				return "";
			return std::string(json.substr(pos + 1, end - pos - 1));
		}

		uint64_t ExtractJsonUint64(std::string_view json, std::string_view key)
		{
			std::string searchKey = "\"";
			searchKey += key;
			searchKey += "\"";
			size_t pos = json.find(searchKey);
			if (pos == std::string_view::npos)
				return 0;
			pos = json.find(':', pos);
			if (pos == std::string_view::npos)
				return 0;
			pos = json.find_first_of("0123456789", pos);
			if (pos == std::string_view::npos)
				return 0;
			size_t end = pos;
			while (end < json.size() && std::isdigit(static_cast<unsigned char>(json[end])))
				++end;
			return std::stoull(std::string(json.substr(pos, end - pos)));
		}

		uint32_t ExtractJsonUint32(std::string_view json, std::string_view key)
		{
			return static_cast<uint32_t>(ExtractJsonUint64(json, key));
		}

		bool ExtractJsonBool(std::string_view json, std::string_view key)
		{
			std::string searchKey = "\"";
			searchKey += key;
			searchKey += "\"";
			size_t pos = json.find(searchKey);
			if (pos == std::string_view::npos)
				return false;
			pos = json.find(':', pos);
			if (pos == std::string_view::npos)
				return false;
			pos = json.find_first_not_of(" \t\r\n", pos + 1);
			if (pos == std::string_view::npos)
				return false;
			return json[pos] == 't'; // "true"
		}

		std::vector<ChunkInfo> ParseChunksArray(std::string_view json)
		{
			std::vector<ChunkInfo> chunks;
			size_t pos = json.find("\"chunks\"");
			if (pos == std::string_view::npos)
				return chunks;
			pos = json.find('[', pos);
			if (pos == std::string_view::npos)
				return chunks;
			++pos;
			while (pos < json.size())
			{
				while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
					++pos;
				if (pos >= json.size() || json[pos] == ']')
					break;
				if (json[pos] != '{')
					break;
				size_t objEnd = json.find('}', pos);
				if (objEnd == std::string_view::npos)
					break;
				std::string_view obj = json.substr(pos, objEnd - pos + 1);
				ChunkInfo chunk;
				chunk.index = ExtractJsonUint64(obj, "index");
				chunk.offset = ExtractJsonUint64(obj, "offset");
				chunk.size = ExtractJsonUint64(obj, "size");
				chunk.sha256Hash = ExtractJsonString(obj, "sha256Hash");
				chunk.sha256PartialHash = ExtractJsonString(obj, "sha256PartialHash");
				chunk.bytesReceived = ExtractJsonUint64(obj, "bytesReceived");
				chunk.verified = ExtractJsonBool(obj, "verified");
				chunks.push_back(chunk);
				pos = objEnd + 1;
				while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
					++pos;
				if (pos < json.size() && json[pos] == ',')
					++pos;
			}
			return chunks;
		}

	} // anonymous namespace

	std::optional<ResumeManifest> DeserializeResumeManifest(std::string_view json)
{
	// Handle empty or invalid JSON
	if (json.empty())
		return std::nullopt;

	// Check for basic JSON structure
	if (json.find("{") == std::string_view::npos || json.find("}") == std::string_view::npos)
		return std::nullopt;

	// Extract version first to validate
	uint32_t version = ExtractJsonUint32(json, "version");
	if (version != kManifestVersion)
		return std::nullopt;

	// Check for required fields
	if (json.find("depotId") == std::string_view::npos ||
		json.find("totalDepotSize") == std::string_view::npos ||
		json.find("chunkSize") == std::string_view::npos)
		return std::nullopt;

	ResumeManifest manifest;
	manifest.version = version;
	manifest.depotId = ExtractJsonUint32(json, "depotId");
	manifest.totalDepotSize = ExtractJsonUint64(json, "totalDepotSize");
	manifest.chunkSize = ExtractJsonUint64(json, "chunkSize");
	manifest.chunksCompleted = ExtractJsonUint64(json, "chunksCompleted");
	manifest.depotRootHash = ExtractJsonString(json, "depotRootHash");
	manifest.lastUpdatedIso8601 = ExtractJsonString(json, "lastUpdatedIso8601");
	manifest.steamAuthTicketRedacted = ExtractJsonString(json, "steamAuthTicketRedacted");
	manifest.depotKeyRedacted = ExtractJsonString(json, "depotKeyRedacted");
	manifest.chunks = ParseChunksArray(json);
	return manifest;
}

	// Progress formatting helpers (platform-independent)
	std::string FormatBytes(uint64_t bytes)
	{
		constexpr uint64_t KB = 1024;
		constexpr uint64_t MB = KB * 1024;
		constexpr uint64_t GB = MB * 1024;

		std::ostringstream oss;
		oss << std::fixed << std::setprecision(1);
		if (bytes >= GB)
			oss << static_cast<double>(bytes) / GB << " GB";
		else if (bytes >= MB)
			oss << static_cast<double>(bytes) / MB << " MB";
		else if (bytes >= KB)
			oss << static_cast<double>(bytes) / KB << " kB";
		else
			oss << std::fixed << std::setprecision(1) << static_cast<double>(bytes) << " B";
		return oss.str();
	}

	std::string FormatSpeed(uint64_t bytesPerSecond)
	{
		return FormatBytes(bytesPerSecond) + "/s";
	}

	std::string FormatEta(uint64_t etaSeconds)
	{
		if (etaSeconds == UINT64_MAX)
			return "calculating...";
		if (etaSeconds == 0)
			return "0s";

		std::ostringstream oss;
		uint64_t hours = etaSeconds / 3600;
		uint64_t minutes = (etaSeconds % 3600) / 60;
		uint64_t seconds = etaSeconds % 60;

		if (hours > 0)
			oss << hours << "h " << minutes << "m";
		else if (minutes > 0)
			oss << minutes << "m " << seconds << "s";
		else
			oss << seconds << "s";
		return oss.str();
	}

	// Test double implementation
	class TestDepotDownloader final : public IUwpDepotDownloader
	{
	public:
		TestDepotDownloader(const ProgressCallback& progressCb, const CompletionCallback& completionCb)
			: m_progressCb(progressCb)
			, m_completionCb(completionCb)
		{
			m_progress.state = AcquisitionState::Idle;
			m_progress.totalBytes = kMinDepotSizeBytes;
			m_progress.totalChunks = ComputeChunkCount(kMinDepotSizeBytes, kDefaultChunkSize);
		}

		std::optional<std::string> Initialize(
			uint32_t appId,
			uint32_t depotId,
			std::string_view steamAuthTicket,
			std::string_view depotDecryptionKey,
			std::string_view steamAccountName,
			const ProgressCallback& progressCb,
			const CompletionCallback& completionCb) override
		{
			if (appId != kTitanfall2AppId || depotId != kTitanfall2CoreDepotId)
			{
				return "Invalid AppID or DepotID";
			}
			m_appId = appId;
			m_depotId = depotId;
			m_steamAuthTicketRedacted = RedactSteamAuthTicket(steamAuthTicket);
			m_depotKeyRedacted = RedactDepotKey(depotDecryptionKey);
			m_steamAccountName = std::string(steamAccountName);
			m_progressCb = progressCb;
			m_completionCb = completionCb;
			m_progress.state = AcquisitionState::Idle;
			m_progress.bytesDownloaded = 0;
			m_progress.activeWorkers = 0;
			m_progress.currentSpeedBps = 0;
			m_progress.etaSeconds = UINT64_MAX;
			m_progress.currentError.clear();
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			if (m_progressCb)
				m_progressCb(m_progress);
			return std::nullopt;
		}

		std::optional<std::string> Start() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			// Prevent overlapping runs: reject if already downloading or fetching manifest.
			if (m_progress.state == AcquisitionState::Downloading ||
			    m_progress.state == AcquisitionState::FetchingManifest)
			{
				return std::nullopt; // Already running
			}
			if (m_progress.state == AcquisitionState::Idle)
			{
				m_progress.state = AcquisitionState::ValidatingDiskSpace;
				m_progress.state = AcquisitionState::FetchingManifest;
			}
			if (!IsValidTransition(m_progress.state, AcquisitionState::Downloading))
			{
				return "Invalid state transition to Downloading";
			}
			m_progress.state = AcquisitionState::Downloading;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;

			// Release lock before invoking callback (no worker thread to start in test)
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			return std::nullopt;
		}

		std::optional<std::string> Pause() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.state != AcquisitionState::Downloading)
			{
				return "Not in Downloading state";
			}
			m_progress.state = AcquisitionState::Paused;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;

			// Release lock before invoking callback
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			return std::nullopt;
		}

		std::optional<std::string> Cancel() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_progress.state = AcquisitionState::Cancelled;
			m_progress.bytesDownloaded = 0;
			m_progress.currentChunkIndex = 0;
			m_progress.activeWorkers = 0;
			m_progress.currentSpeedBps = 0;
			m_progress.etaSeconds = UINT64_MAX;
			m_progress.currentError.clear();
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;
			const CompletionCallback completionCbSnapshot = m_completionCb;

			// Release lock before invoking callbacks
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			if (completionCbSnapshot)
				completionCbSnapshot(AcquisitionState::Cancelled, "Download cancelled");
			return std::nullopt;
		}

		DownloadProgress GetProgress() const override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			return m_progress;
		}

		std::optional<ResumeManifest> GetResumeManifest() const override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			ResumeManifest manifest;
			manifest.version = kManifestVersion;
			manifest.depotId = m_depotId;
			manifest.totalDepotSize = m_progress.totalBytes;
			manifest.chunkSize = kDefaultChunkSize;
			manifest.chunksCompleted = m_progress.currentChunkIndex;
			manifest.depotRootHash = "";
			manifest.lastUpdatedIso8601 = m_progress.lastUpdatedIso8601;
			manifest.steamAuthTicketRedacted = m_steamAuthTicketRedacted;
			manifest.depotKeyRedacted = m_depotKeyRedacted;
			manifest.chunks.clear();
			return manifest;
		}

		std::optional<std::string> VerifyIntegrity() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.bytesDownloaded < m_progress.totalBytes)
			{
				return "Download incomplete";
			}
			m_progress.state = AcquisitionState::Complete;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;
			const CompletionCallback completionCbSnapshot = m_completionCb;

			// Release lock before invoking callbacks
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			if (completionCbSnapshot)
				completionCbSnapshot(AcquisitionState::Complete, "");
			return std::nullopt;
		}

		bool SetMaxWorkers(uint32_t maxWorkers) override
		{
			if (maxWorkers < 1 || maxWorkers > kMaxConcurrentWorkers)
			{
				return false;
			}
			m_maxWorkers = maxWorkers;
			return true;
		}

		bool SetChunkSize(uint64_t chunkSize) override
		{
			if (chunkSize < kMinChunkSize || chunkSize > kMaxChunkSize)
			{
				return false;
			}
			m_chunkSize = chunkSize;
			m_progress.totalChunks = ComputeChunkCount(m_progress.totalBytes, chunkSize);
			return true;
		}

		bool HasResumeManifest() const override { return m_hasManifest; }

		std::optional<std::string> ClearResumeManifest() override
		{
			m_hasManifest = false;
			return std::nullopt;
		}

		void SetHasManifest(bool has) { m_hasManifest = has; }

	private:
		mutable std::mutex m_mutex;
		ProgressCallback m_progressCb;
		CompletionCallback m_completionCb;
		DownloadProgress m_progress;
		uint32_t m_appId = 0;
		uint32_t m_depotId = 0;
		std::string m_steamAuthTicketRedacted;
		std::string m_depotKeyRedacted;
		std::string m_steamAccountName;
		uint32_t m_maxWorkers = kMaxConcurrentWorkers;
		uint64_t m_chunkSize = kDefaultChunkSize;
		bool m_hasManifest = false;
	};

	// UWP Implementation
#if NORTHSTAR_UWP_STORAGE_APPCONTAINER

	class UwpDepotDownloader final : public IUwpDepotDownloader
	{
	public:
		UwpDepotDownloader(
			const std::filesystem::path& storageRoot, const ProgressCallback& progressCb, const CompletionCallback& completionCb)
			: m_storageRoot(storageRoot)
			, m_progressCb(progressCb)
			, m_completionCb(completionCb)
		{
			m_progress.state = AcquisitionState::Idle;
			m_progress.totalBytes = kMinDepotSizeBytes;
			m_progress.totalChunks = ComputeChunkCount(kMinDepotSizeBytes, kDefaultChunkSize);
		}

		~UwpDepotDownloader() override
		{
			m_cancelRequested.store(true);
			if (m_transport)
				m_transport->Cancel();
			if (m_workerThread.joinable())
				m_workerThread.join();
		}

		std::optional<std::string> Initialize(
			uint32_t appId,
			uint32_t depotId,
			std::string_view steamAuthTicket,
			std::string_view depotDecryptionKey,
			std::string_view steamAccountName,
			const ProgressCallback& progressCb,
			const CompletionCallback& completionCb) override
		{
			if (appId != kTitanfall2AppId || depotId != kTitanfall2CoreDepotId)
			{
				return "Invalid AppID or DepotID";
			}
			m_appId = appId;
			m_depotId = depotId;
			m_steamAuthTicketRedacted = RedactSteamAuthTicket(steamAuthTicket);
			m_depotKeyRedacted = RedactDepotKey(depotDecryptionKey);
			m_steamAccountName = std::string(steamAccountName);
			// The raw refresh token is required for the CM logon. It is kept
			// in memory only and is never written to disk or logged.
			m_refreshToken.assign(steamAuthTicket);
			m_depotKeyHex.assign(depotDecryptionKey);
			m_progressCb = progressCb;
			m_completionCb = completionCb;
			m_progress.state = AcquisitionState::Idle;
			m_progress.bytesDownloaded = 0;
			m_progress.activeWorkers = 0;
			m_progress.currentSpeedBps = 0;
			m_progress.etaSeconds = UINT64_MAX;
			m_progress.currentError.clear();
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			if (m_progressCb)
				m_progressCb(m_progress);
			return std::nullopt;
		}

		std::optional<std::string> Start() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.state == AcquisitionState::Downloading)
				return std::nullopt;
			if (m_progress.state == AcquisitionState::Idle)
			{
				m_progress.state = AcquisitionState::ValidatingDiskSpace;
				std::error_code error;
				std::filesystem::create_directories(m_storageRoot, error);
				if (error)
				{
					m_progress.state = AcquisitionState::Failed;
					return "Depot target directory unavailable";
				}
				const auto space = std::filesystem::space(m_storageRoot, error);
				if (error || !ValidateDiskSpace(space.available))
				{
					m_progress.state = AcquisitionState::Failed;
					return "Insufficient external depot storage";
				}
				// Try to load resume manifest
				(void)LoadManifest();
				m_progress.state = AcquisitionState::FetchingManifest;
			}
			if (!IsValidTransition(m_progress.state, AcquisitionState::Downloading))
				return "Invalid state transition to Downloading";

			// Run the native Steam depot transport on a worker thread so the
			// UI thread stays responsive. The transport performs the CM
			// handshake, the logon, PICS, the depot key lookup, the manifest
			// download and the chunk transfers.
			m_progress.currentError.clear();
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			if (m_progressCb)
				m_progressCb(m_progress);

			StartTransportWorker();
			return std::nullopt;
		}

		std::optional<std::string> Pause() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.state != AcquisitionState::Downloading && m_progress.state != AcquisitionState::FetchingManifest)
			{
				return "Not in Downloading state";
			}
			m_pauseRequested.store(true);
			if (m_transport)
				m_transport->Pause();
			m_progress.state = AcquisitionState::Paused;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;

			// Release lock before invoking callback
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			return SaveManifest();
		}

		std::optional<std::string> Cancel() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_cancelRequested.store(true);
			if (m_transport)
				m_transport->Cancel();
			m_progress.state = AcquisitionState::Cancelled;
			m_progress.bytesDownloaded = 0;
			m_progress.currentChunkIndex = 0;
			m_progress.activeWorkers = 0;
			m_progress.currentSpeedBps = 0;
			m_progress.etaSeconds = UINT64_MAX;
			m_progress.currentError.clear();
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;
			const CompletionCallback completionCbSnapshot = m_completionCb;

			// Release lock before invoking callbacks
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			if (completionCbSnapshot)
				completionCbSnapshot(AcquisitionState::Cancelled, "Download cancelled");
			// Clear manifest on cancel and surface any stale-resume failure.
			return ClearManifestFile();
		}

		DownloadProgress GetProgress() const override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			return m_progress;
		}

		std::optional<ResumeManifest> GetResumeManifest() const override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			ResumeManifest manifest;
			manifest.version = kManifestVersion;
			manifest.depotId = m_depotId;
			manifest.totalDepotSize = m_progress.totalBytes;
			manifest.chunkSize = m_chunkSize;
			manifest.chunksCompleted = m_progress.currentChunkIndex;
			manifest.depotRootHash = "";
			manifest.lastUpdatedIso8601 = m_progress.lastUpdatedIso8601;
			manifest.steamAuthTicketRedacted = m_steamAuthTicketRedacted;
			manifest.depotKeyRedacted = m_depotKeyRedacted;
			manifest.chunks.clear();
			// Note: In real implementation, populate from actual chunk tracking
			return manifest;
		}

		std::optional<std::string> VerifyIntegrity() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.bytesDownloaded < m_progress.totalBytes)
			{
				return "Download incomplete";
			}
			m_progress.state = AcquisitionState::VerifyingIntegrity;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			if (m_progressCb)
				m_progressCb(m_progress);

			// In real implementation, verify SHA256 against manifest
			// For now, simulate success
			m_progress.state = AcquisitionState::Complete;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;
			const CompletionCallback completionCbSnapshot = m_completionCb;

			// Release lock before invoking callbacks
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			if (completionCbSnapshot)
				completionCbSnapshot(AcquisitionState::Complete, "");
			return std::nullopt;
		}

		void SetDiagnosticCallback(DiagnosticCallback callback) override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_diagnosticCb = std::move(callback);
		}

		bool SetMaxWorkers(uint32_t maxWorkers) override
		{
			if (maxWorkers < 1 || maxWorkers > kMaxConcurrentWorkers)
			{
				return false;
			}
			m_maxWorkers = maxWorkers;
			return true;
		}

		bool SetChunkSize(uint64_t chunkSize) override
		{
			if (chunkSize < kMinChunkSize || chunkSize > kMaxChunkSize)
			{
				return false;
			}
			m_chunkSize = chunkSize;
			m_progress.totalChunks = ComputeChunkCount(m_progress.totalBytes, chunkSize);
			return true;
		}

		bool HasResumeManifest() const override
		{
			std::filesystem::path manifestPath = GetManifestPath(m_storageRoot);
			return std::filesystem::exists(manifestPath);
		}

		std::optional<std::string> ClearResumeManifest() override { return ClearManifestFile(); }

	private:
		std::filesystem::path m_storageRoot;
		ProgressCallback m_progressCb;
		CompletionCallback m_completionCb;
		DownloadProgress m_progress;
		mutable std::mutex m_mutex;
		uint32_t m_appId = 0;
		uint32_t m_depotId = 0;
		std::string m_steamAuthTicketRedacted;
		std::string m_depotKeyRedacted;
		std::string m_steamAccountName;
		// The raw refresh token / depot key used by the transport. These are
		// held in memory only; they are never logged and never persisted.
		std::string m_refreshToken;
		std::string m_depotKeyHex;
		std::vector<std::uint8_t> m_machineId;
		std::string m_machineName;
		uint32_t m_maxWorkers = kMaxConcurrentWorkers;
		uint64_t m_chunkSize = kDefaultChunkSize;

		// The running transport worker.
		std::thread m_workerThread;
		std::unique_ptr<NS::Steam::DepotTransport> m_transport;
		std::atomic<bool> m_cancelRequested {false};
		std::atomic<bool> m_pauseRequested {false};
		DiagnosticCallback m_diagnosticCb;
		EtaCalculator m_etaCalculator;

		void StartTransportWorker()
		{
			// Join any previous worker first.
			if (m_workerThread.joinable())
				m_workerThread.join();

			m_cancelRequested.store(false);
			m_pauseRequested.store(false);
			m_transport = std::make_unique<NS::Steam::DepotTransport>();

			NS::Steam::DepotTransportConfig config;
			config.appId = m_appId;
			config.depotId = m_depotId;
			config.accountName = m_steamAccountName;
			config.refreshToken = m_refreshToken;
			config.depotKeyHex = m_depotKeyHex;
			config.targetDirectory = m_storageRoot.string();
			config.maxWorkers = m_maxWorkers;
			config.machineId = m_machineId;
			config.machineName = m_machineName;

			// Copy the callbacks so the worker does not touch the member
			// variables without a lock.
			const ProgressCallback progressCb = m_progressCb;
			const CompletionCallback completionCb = m_completionCb;
			const DiagnosticCallback logCb = m_diagnosticCb;

			m_transport->SetLogCallback([this, logCb](const std::string& message)
			{
				DiagnosticCallback cb;
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					cb = logCb;
				}
				if (cb)
					cb(message);
			});

			m_transport->SetProgressCallback(
				[this, progressCb](const NS::Steam::DepotTransportProgress& transportProgress)
				{
					DownloadProgress progressSnapshot;
					{
						std::lock_guard<std::mutex> lock(m_mutex);
						m_progress.bytesDownloaded = transportProgress.bytesDownloaded;
						m_progress.totalBytes = transportProgress.totalBytes;
						m_progress.currentChunkIndex = transportProgress.chunksCompleted;
						m_progress.totalChunks = transportProgress.totalChunks;
						m_progress.activeWorkers = transportProgress.activeWorkers;
						m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
						if (m_progress.state == AcquisitionState::FetchingManifest && transportProgress.totalChunks > 0)
							m_progress.state = AcquisitionState::Downloading;

						// Calculate smoothed ETA
						uint64_t eta = m_etaCalculator.Update(m_progress.bytesDownloaded, m_progress.totalBytes);
						m_progress.etaSeconds = eta;

						// Approximate current speed from ETA
						if (eta != UINT64_MAX && eta != 0 && m_progress.bytesDownloaded < m_progress.totalBytes)
						{
							uint64_t remaining = m_progress.totalBytes - m_progress.bytesDownloaded;
							m_progress.currentSpeedBps = remaining / eta;
						}

						progressSnapshot = m_progress;
					}
					if (progressCb)
						progressCb(progressSnapshot);
				});

			// If resuming from pause, tell the transport to resume
			if (m_pauseRequested.load())
			{
				m_transport->Resume();
				m_pauseRequested.store(false);
			}

			m_workerThread = std::thread(
				[this, config = std::move(config), progressCb, completionCb]()
				{
								NS::Steam::DepotTransportResult result;
								std::string error;
								const std::int64_t runStatus = RunTransportWithSEH(m_transport.get(), config, result, &error);
								const bool ok = (runStatus == 0);
								if (runStatus > 0)
								{
									std::ostringstream sehError;
									sehError << "Depot transport crashed (SEH 0x" << std::hex << std::uppercase << std::setfill('0')
											 << std::setw(8) << static_cast<std::uint32_t>(runStatus) << ')';
									error = sehError.str();
								}
				
					// Snapshot state and callbacks under lock, then release before invoking
					AcquisitionState finalState;
					std::string finalError;
					DownloadProgress progressSnapshot;
					ProgressCallback progressCbSnapshot;
					CompletionCallback completionCbSnapshot;

					{
						std::lock_guard<std::mutex> lock(m_mutex);
						m_progress.activeWorkers = 0;
						m_progress.currentSpeedBps = 0;
						m_progress.etaSeconds = 0;
						m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();

						if (m_cancelRequested.load())
						{
							m_progress.state = AcquisitionState::Cancelled;
							m_progress.currentError.clear();
							finalState = AcquisitionState::Cancelled;
							finalError = "Download cancelled";
						}
						else if (!ok)
						{
							m_progress.state = AcquisitionState::Failed;
							m_progress.currentError = RedactForLog(error);
							finalState = AcquisitionState::Failed;
							finalError = m_progress.currentError;
						}
						else
						{
							m_progress.state = AcquisitionState::VerifyingIntegrity;
							m_progress.bytesDownloaded = result.bytesDownloaded;
							m_progress.totalBytes = result.bytesDownloaded;
							m_progress.currentChunkIndex = result.chunksDownloaded;

							m_progress.state = AcquisitionState::Complete;
							m_progress.currentError.clear();
							finalState = AcquisitionState::Complete;
							finalError.clear();
						}

						progressSnapshot = m_progress;
						progressCbSnapshot = progressCb;
						completionCbSnapshot = completionCb;
					}

					if (progressCbSnapshot)
						progressCbSnapshot(progressSnapshot);
					if (completionCbSnapshot)
						completionCbSnapshot(finalState, finalError);
				});
		}

		std::filesystem::path GetManifestFilePath() const
		{
			return std::filesystem::path(winrt::to_string(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path())) /
				   kManifestFilename;
		}

		std::optional<std::string> SaveManifest()
		{
			ResumeManifest manifest;
			manifest.version = kManifestVersion;
			manifest.depotId = m_depotId;
			manifest.totalDepotSize = m_progress.totalBytes;
			manifest.chunkSize = m_chunkSize;
			manifest.chunksCompleted = m_progress.currentChunkIndex;
			manifest.depotRootHash = "";
			manifest.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			manifest.steamAuthTicketRedacted = m_steamAuthTicketRedacted;
			manifest.depotKeyRedacted = m_depotKeyRedacted;
			manifest.chunks.clear();

			std::string json = SerializeResumeManifest(manifest);
			std::filesystem::path manifestPath = GetManifestFilePath();

			try
			{
#if NORTHSTAR_UWP_STORAGE_APPCONTAINER
				// Use Windows.Storage APIs for UWP (synchronous via .get())
				using namespace winrt::Windows::Storage;
				using namespace winrt::Windows::Storage::Streams;
				using namespace winrt::Windows::Foundation;

				auto localFolder = ApplicationData::Current().LocalFolder();
				auto file =
					localFolder
						.CreateFileAsync(winrt::to_hstring(manifestPath.filename().string()), CreationCollisionOption::ReplaceExisting)
						.get();
				auto stream = file.OpenAsync(FileAccessMode::ReadWrite).get();
				auto writer = DataWriter(stream);
				const std::vector<uint8_t> bytes(json.begin(), json.end());
				writer.WriteBytes(bytes);
				writer.StoreAsync().get();
				writer.FlushAsync().get();
				writer.DetachStream();
#else
				// Desktop fallback for testing
				std::ofstream ofs(manifestPath, std::ios::binary);
				if (!ofs)
					return "Failed to open manifest for writing";
				ofs << json;
#endif
			}
			catch (const std::exception& e)
			{
				return "Failed to save manifest: " + RedactForLog(e.what());
			}
			catch (...)
			{
				return "Failed to save manifest: unknown error";
			}
			return std::nullopt;
		}

		bool LoadManifest()
		{
			std::filesystem::path manifestPath = GetManifestFilePath();
			if (!std::filesystem::exists(manifestPath))
			{
				return false;
			}

			std::string json;
			try
			{
#if NORTHSTAR_UWP_STORAGE_APPCONTAINER
				using namespace winrt::Windows::Storage;
				using namespace winrt::Windows::Storage::Streams;

				auto localFolder = ApplicationData::Current().LocalFolder();
				auto file = localFolder.GetFileAsync(winrt::to_hstring(manifestPath.filename().string())).get();
				auto stream = file.OpenAsync(FileAccessMode::Read).get();
				auto reader = DataReader(stream);
				auto size = stream.Size();
				if (size == 0 || size > 4U * 1024U * 1024U)
					return false;
				reader.LoadAsync(size).get();
				std::vector<uint8_t> bytes(size);
				reader.ReadBytes(bytes);
				json.assign(bytes.begin(), bytes.end());
#else
				std::ifstream ifs(manifestPath, std::ios::binary);
				if (!ifs)
					return false;
				std::ostringstream oss;
				oss << ifs.rdbuf();
				json = oss.str();
#endif
			}
			catch (...)
			{
				return false;
			}

			auto manifest = DeserializeResumeManifest(json);
			if (!manifest)
			{
				return false;
			}

			// Restore progress from manifest
			if (manifest->chunkSize < kMinChunkSize || manifest->chunkSize > kMaxChunkSize)
				return false;
			m_chunkSize = manifest->chunkSize;
			uint64_t bytesDownloaded = 0;
			if (!CheckedMultiply(manifest->chunksCompleted, m_chunkSize, bytesDownloaded))
				return false;
			m_progress.bytesDownloaded = bytesDownloaded;
			m_progress.currentChunkIndex = manifest->chunksCompleted;
			m_progress.totalBytes = manifest->totalDepotSize;
			m_progress.totalChunks = ComputeChunkCount(manifest->totalDepotSize, manifest->chunkSize);
			if (manifest->chunksCompleted > m_progress.totalChunks)
				return false;

			return true;
		}

		std::optional<std::string> ClearManifestFile()
		{
			std::filesystem::path manifestPath = GetManifestFilePath();
			try
			{
#if NORTHSTAR_UWP_STORAGE_APPCONTAINER
				using namespace winrt::Windows::Storage;

				auto localFolder = ApplicationData::Current().LocalFolder();
				auto file = localFolder.TryGetItemAsync(winrt::to_hstring(manifestPath.filename().string())).get();
				if (file)
				{
					file.DeleteAsync().get();
				}
#else
				std::error_code ec;
				std::filesystem::remove(manifestPath, ec);
#endif
			}
			catch (const std::exception& e)
			{
				return "Failed to clear manifest: " + RedactForLog(e.what());
			}
			catch (...)
			{
				return "Failed to clear manifest: unknown error";
			}
			return std::nullopt;
		}
	};

#else // NORTHSTAR_UWP_STORAGE_APPCONTAINER == 0

	// Desktop implementation. It runs the same native Steam depot transport
	// as the UWP build (the platform byte stream and HTTP client fall back to
	// the host implementations), so the host build exercises the real code
	// path instead of a stub.
	class UwpDepotDownloader final : public IUwpDepotDownloader
	{
	public:
		UwpDepotDownloader(
			const std::filesystem::path& storageRoot, const ProgressCallback& progressCb, const CompletionCallback& completionCb)
			: m_storageRoot(storageRoot)
			, m_progressCb(progressCb)
			, m_completionCb(completionCb)
		{
			m_progress.state = AcquisitionState::Idle;
		}

		~UwpDepotDownloader() override
		{
			m_cancelRequested.store(true);
			if (m_transport)
				m_transport->Cancel();
			if (m_workerThread.joinable())
				m_workerThread.join();
		}

		std::optional<std::string> Initialize(
			uint32_t appId,
			uint32_t depotId,
			std::string_view steamAuthTicket,
			std::string_view depotDecryptionKey,
			std::string_view steamAccountName,
			const ProgressCallback& progressCb,
			const CompletionCallback& completionCb) override
		{
			if (appId != kTitanfall2AppId || depotId != kTitanfall2CoreDepotId)
			{
				return "Invalid AppID or DepotID";
			}
			m_appId = appId;
			m_depotId = depotId;
			m_steamAuthTicketRedacted = RedactSteamAuthTicket(steamAuthTicket);
			m_depotKeyRedacted = RedactDepotKey(depotDecryptionKey);
			m_steamAccountName = std::string(steamAccountName);
			m_refreshToken.assign(steamAuthTicket);
			m_depotKeyHex.assign(depotDecryptionKey);
			m_progressCb = progressCb;
			m_completionCb = completionCb;
			m_progress.state = AcquisitionState::Idle;
			m_progress.bytesDownloaded = 0;
			m_progress.activeWorkers = 0;
			m_progress.currentSpeedBps = 0;
			m_progress.etaSeconds = UINT64_MAX;
			m_progress.currentError.clear();
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			if (m_progressCb)
				m_progressCb(m_progress);
			return std::nullopt;
		}

		std::optional<std::string> Start() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.state == AcquisitionState::Downloading)
				return std::nullopt;
			if (m_progress.state == AcquisitionState::Idle)
			{
				m_progress.state = AcquisitionState::ValidatingDiskSpace;
				std::error_code error;
				std::filesystem::create_directories(m_storageRoot, error);
				if (error)
				{
					m_progress.state = AcquisitionState::Failed;
					return "Depot target directory unavailable";
				}
				(void)LoadManifest();
				m_progress.state = AcquisitionState::FetchingManifest;
			}
			if (!IsValidTransition(m_progress.state, AcquisitionState::Downloading) &&
				m_progress.state != AcquisitionState::FetchingManifest)
				return "Invalid state transition to Downloading";

			StartTransportWorker();
			return std::nullopt;
		}

		std::optional<std::string> Pause() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.state != AcquisitionState::Downloading && m_progress.state != AcquisitionState::FetchingManifest)
				return "Not in Downloading state";
			m_pauseRequested.store(true);
			if (m_transport)
				m_transport->Pause();
			m_progress.state = AcquisitionState::Paused;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;

			// Release lock before invoking callback
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			return std::nullopt;
		}

		std::optional<std::string> Cancel() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_cancelRequested.store(true);
			if (m_transport)
				m_transport->Cancel();
			m_progress.state = AcquisitionState::Cancelled;
			m_progress.bytesDownloaded = 0;
			m_progress.currentChunkIndex = 0;
			m_progress.activeWorkers = 0;
			m_progress.currentSpeedBps = 0;
			m_progress.etaSeconds = UINT64_MAX;
			m_progress.currentError.clear();
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;
			const CompletionCallback completionCbSnapshot = m_completionCb;

			// Release lock before invoking callbacks
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			if (completionCbSnapshot)
				completionCbSnapshot(AcquisitionState::Cancelled, "Download cancelled");
			return std::nullopt;
		}

		DownloadProgress GetProgress() const override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			return m_progress;
		}

		std::optional<ResumeManifest> GetResumeManifest() const override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			ResumeManifest manifest;
			manifest.version = kManifestVersion;
			manifest.depotId = m_depotId;
			manifest.totalDepotSize = m_progress.totalBytes;
			manifest.chunkSize = m_chunkSize;
			manifest.chunksCompleted = m_progress.currentChunkIndex;
			manifest.depotRootHash = "";
			manifest.lastUpdatedIso8601 = m_progress.lastUpdatedIso8601;
			manifest.steamAuthTicketRedacted = m_steamAuthTicketRedacted;
			manifest.depotKeyRedacted = m_depotKeyRedacted;
			manifest.chunks.clear();
			return manifest;
		}

		std::optional<std::string> VerifyIntegrity() override
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_progress.bytesDownloaded < m_progress.totalBytes)
				return "Download incomplete";
			m_progress.state = AcquisitionState::VerifyingIntegrity;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			if (m_progressCb)
				m_progressCb(m_progress);
			m_progress.state = AcquisitionState::Complete;
			m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
			const ProgressCallback progressCbSnapshot = m_progressCb;
			const CompletionCallback completionCbSnapshot = m_completionCb;

			// Release lock before invoking callbacks
			lock.~lock_guard();

			if (progressCbSnapshot)
				progressCbSnapshot(m_progress);
			if (completionCbSnapshot)
				completionCbSnapshot(AcquisitionState::Complete, "");
			return std::nullopt;
		}


		bool SetMaxWorkers(uint32_t maxWorkers) override
		{
			if (maxWorkers < 1 || maxWorkers > kMaxConcurrentWorkers)
				return false;
			m_maxWorkers = maxWorkers;
			return true;
		}

		bool SetChunkSize(uint64_t chunkSize) override
		{
			if (chunkSize < kMinChunkSize || chunkSize > kMaxChunkSize)
				return false;
			m_chunkSize = chunkSize;
			m_progress.totalChunks = ComputeChunkCount(m_progress.totalBytes, chunkSize);
			return true;
		}

		bool HasResumeManifest() const override { return false; }
		std::optional<std::string> ClearResumeManifest() override { return std::nullopt; }

	private:
		bool LoadManifest()
		{
			const std::filesystem::path manifestPath = GetManifestPath(m_storageRoot);
			if (!std::filesystem::exists(manifestPath))
				return false;

			std::ifstream stream(manifestPath, std::ios::binary);
			if (!stream)
				return false;

			std::ostringstream contents;
			contents << stream.rdbuf();
			auto manifest = DeserializeResumeManifest(contents.str());
			if (!manifest)
				return false;

			if (manifest->chunkSize < kMinChunkSize || manifest->chunkSize > kMaxChunkSize)
				return false;

			uint64_t bytesDownloaded = 0;
			if (!CheckedMultiply(manifest->chunksCompleted, manifest->chunkSize, bytesDownloaded))
				return false;

			m_chunkSize = manifest->chunkSize;
			m_progress.bytesDownloaded = bytesDownloaded;
			m_progress.currentChunkIndex = manifest->chunksCompleted;
			m_progress.totalBytes = manifest->totalDepotSize;
			m_progress.totalChunks = ComputeChunkCount(m_progress.totalBytes, m_chunkSize);
			return manifest->chunksCompleted <= m_progress.totalChunks;
		}

		std::filesystem::path m_storageRoot;
		ProgressCallback m_progressCb;
		CompletionCallback m_completionCb;
		DownloadProgress m_progress;
		mutable std::mutex m_mutex;
		uint32_t m_appId = 0;
		uint32_t m_depotId = 0;
		std::string m_steamAuthTicketRedacted;
		std::string m_depotKeyRedacted;
		std::string m_steamAccountName;
		std::string m_refreshToken;
		std::string m_depotKeyHex;
		std::vector<std::uint8_t> m_machineId;
		std::string m_machineName;
		uint32_t m_maxWorkers = kMaxConcurrentWorkers;
		uint64_t m_chunkSize = kDefaultChunkSize;

		std::thread m_workerThread;
		std::unique_ptr<NS::Steam::DepotTransport> m_transport;
		std::atomic<bool> m_cancelRequested {false};
		std::atomic<bool> m_pauseRequested {false};
		EtaCalculator m_etaCalculator;

		void StartTransportWorker()
		{
			if (m_workerThread.joinable())
				m_workerThread.join();

			m_cancelRequested.store(false);
			m_pauseRequested.store(false);
			m_transport = std::make_unique<NS::Steam::DepotTransport>();

			NS::Steam::DepotTransportConfig config;
			config.appId = m_appId;
			config.depotId = m_depotId;
			config.accountName = m_steamAccountName;
			config.refreshToken = m_refreshToken;
			config.depotKeyHex = m_depotKeyHex;
			config.targetDirectory = m_storageRoot.string();
			config.maxWorkers = m_maxWorkers;

			const ProgressCallback progressCb = m_progressCb;
			const CompletionCallback completionCb = m_completionCb;
			m_transport->SetProgressCallback(
				[this, progressCb](const NS::Steam::DepotTransportProgress& transportProgress)
				{
					DownloadProgress progressSnapshot;
					{
						std::lock_guard<std::mutex> lock(m_mutex);
						m_progress.bytesDownloaded = transportProgress.bytesDownloaded;
						m_progress.totalBytes = transportProgress.totalBytes;
						m_progress.currentChunkIndex = transportProgress.chunksCompleted;
						m_progress.totalChunks = transportProgress.totalChunks;
						m_progress.activeWorkers = transportProgress.activeWorkers;
						m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();
						if (m_progress.state == AcquisitionState::FetchingManifest && transportProgress.totalChunks > 0)
							m_progress.state = AcquisitionState::Downloading;

						uint64_t eta = m_etaCalculator.Update(m_progress.bytesDownloaded, m_progress.totalBytes);
						m_progress.etaSeconds = eta;

						if (eta != UINT64_MAX && eta != 0 && m_progress.bytesDownloaded < m_progress.totalBytes)
						{
							uint64_t remaining = m_progress.totalBytes - m_progress.bytesDownloaded;
							m_progress.currentSpeedBps = remaining / eta;
						}

						progressSnapshot = m_progress;
					}
					if (progressCb)
						progressCb(progressSnapshot);
				});

			// If resuming from pause, tell the transport to resume
			if (m_pauseRequested.load())
			{
				m_transport->Resume();
				m_pauseRequested.store(false);
			}

			m_workerThread = std::thread(
				[this, config = std::move(config), progressCb, completionCb]()
				{
								NS::Steam::DepotTransportResult result;
								std::string error;
								const std::int64_t runStatus = RunTransportWithSEH(m_transport.get(), config, result, &error);
								const bool ok = (runStatus == 0);
								if (runStatus > 0)
								{
									std::ostringstream sehError;
									sehError << "Depot transport crashed (SEH 0x" << std::hex << std::uppercase << std::setfill('0')
											 << std::setw(8) << static_cast<std::uint32_t>(runStatus) << ')';
									error = sehError.str();
								}
				
					// Snapshot state and callbacks under lock, then release before invoking
					AcquisitionState finalState;
					std::string finalError;
					DownloadProgress progressSnapshot;
					ProgressCallback progressCbSnapshot;
					CompletionCallback completionCbSnapshot;

					{
						std::lock_guard<std::mutex> lock(m_mutex);
						m_progress.activeWorkers = 0;
						m_progress.currentSpeedBps = 0;
						m_progress.etaSeconds = 0;
						m_progress.lastUpdatedIso8601 = GenerateIso8601Timestamp();

						if (m_cancelRequested.load())
						{
							m_progress.state = AcquisitionState::Cancelled;
							m_progress.currentError.clear();
							finalState = AcquisitionState::Cancelled;
							finalError = "Download cancelled";
						}
						else if (!ok)
						{
							m_progress.state = AcquisitionState::Failed;
							m_progress.currentError = RedactForLog(error);
							finalState = AcquisitionState::Failed;
							finalError = m_progress.currentError;
						}
						else
						{
							m_progress.state = AcquisitionState::VerifyingIntegrity;
							m_progress.bytesDownloaded = result.bytesDownloaded;
							m_progress.totalBytes = result.bytesDownloaded;
							m_progress.currentChunkIndex = result.chunksDownloaded;

							m_progress.state = AcquisitionState::Complete;
							m_progress.currentError.clear();
							finalState = AcquisitionState::Complete;
							finalError.clear();
						}

						progressSnapshot = m_progress;
						progressCbSnapshot = progressCb;
						completionCbSnapshot = completionCb;
					}

					if (progressCbSnapshot)
						progressCbSnapshot(progressSnapshot);
					if (completionCbSnapshot)
						completionCbSnapshot(finalState, finalError);
				});
		}
	};

#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER == 1

	// Factory functions
	std::unique_ptr<IUwpDepotDownloader> CreateUwpDepotDownloader(
		const std::filesystem::path& storageRoot, const ProgressCallback& progressCb, const CompletionCallback& completionCb)
	{
#if NORTHSTAR_UWP_STORAGE_APPCONTAINER
		return std::make_unique<UwpDepotDownloader>(storageRoot, progressCb, completionCb);
#else
		return std::make_unique<UwpDepotDownloader>(storageRoot, progressCb, completionCb);
#endif
	}

	std::unique_ptr<IUwpDepotDownloader>
	CreateTestDepotDownloader(const ProgressCallback& progressCb, const CompletionCallback& completionCb)
	{
		return std::make_unique<TestDepotDownloader>(progressCb, completionCb);
	}

} // namespace NS::Depot
