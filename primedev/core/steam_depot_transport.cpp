#include "steam_depot_transport.h"

#include "steam_chunk_transform.h"
#include "steam_crypto.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace NS::Steam
{
	namespace
	{
		// The content server directory vhost used when the CM does not
		// provide a usable one.
		inline constexpr std::string_view kDefaultCdnHost = "cache1-lax1.steamcontent.com";

		// The transport never runs more workers than the depot acquisition
		// policy allows.
		inline constexpr std::uint32_t kMaxTransportWorkers = 4;

		std::string ToHexString(const std::vector<std::uint8_t>& data)
		{
			static const char kDigits[] = "0123456789abcdef";
			std::string output;
			output.reserve(data.size() * 2);
			for (const std::uint8_t byte : data)
			{
				output.push_back(kDigits[(byte >> 4U) & 0x0fu]);
				output.push_back(kDigits[byte & 0x0fu]);
			}
			return output;
		}

		bool HexToBytes(const std::string& hex, std::vector<std::uint8_t>& bytes)
		{
			if (hex.size() % 2 != 0)
				return false;
			bytes.clear();
			bytes.reserve(hex.size() / 2);
			auto nibble = [](char c, int& value) -> bool
			{
				if (c >= '0' && c <= '9')
					value = c - '0';
				else if (c >= 'a' && c <= 'f')
					value = c - 'a' + 10;
				else if (c >= 'A' && c <= 'F')
					value = c - 'A' + 10;
				else
					return false;
				return true;
			};
			for (std::size_t index = 0; index < hex.size(); index += 2)
			{
				int high = 0;
				int low = 0;
				if (!nibble(hex[index], high) || !nibble(hex[index + 1], low))
					return false;
				bytes.push_back(static_cast<std::uint8_t>((high << 4) | low));
			}
			return true;
		}

		// Sanitises a manifest file name into a safe relative path. Any
		// traversal or absolute path component is rejected.
		bool SanitizeRelativePath(const std::string& fileName, std::string& sanitized, std::string* error)
		{
			sanitized.clear();
			if (fileName.empty())
			{
				if (error)
					*error = "The manifest contains an empty file name";
				return false;
			}
			if (fileName.front() == '/' || fileName.find('\\') != std::string::npos || fileName.find(':') != std::string::npos)
			{
				if (error)
					*error = "The manifest contains an unsafe file name";
				return false;
			}

			std::size_t offset = 0;
			while (offset < fileName.size())
			{
				const std::size_t end = fileName.find('/', offset);
				const std::string component = fileName.substr(offset, (end == std::string::npos ? fileName.size() : end) - offset);
				if (component.empty() || component == "." || component == "..")
				{
					if (error)
						*error = "The manifest contains an unsafe file name";
					return false;
				}
				for (const char ch : component)
				{
					const auto byte = static_cast<unsigned char>(ch);
					if (byte < 0x20 || byte == 0x7f || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
						ch == '|')
					{
						if (error)
							*error = "The manifest contains an unsafe file name";
						return false;
					}
				}
				if (!sanitized.empty())
					sanitized.push_back('/');
				sanitized += component;
				if (end == std::string::npos)
					break;
				offset = end + 1;
			}
			return true;
		}
	} // namespace

	struct DepotTransport::Impl
	{
		std::atomic<bool> cancelled {false};
		std::atomic<bool> paused {false};
		mutable std::mutex progressMutex;
		DepotTransportProgress progress;
		TransportProgressCallback progressCallback;
		TransportLogCallback logCallback;

		void ReportProgress()
		{
			TransportProgressCallback callback;
			DepotTransportProgress snapshot;
			{
				std::lock_guard<std::mutex> lock(progressMutex);
				snapshot = progress;
				callback = progressCallback;
			}
			if (callback)
				callback(snapshot);
		}

		void Log(const std::string& message)
		{
			if (logCallback)
				logCallback(message);
		}
	};

	DepotTransport::DepotTransport()
		: m_impl(std::make_unique<Impl>())
	{
	}

	DepotTransport::~DepotTransport() = default;

	void DepotTransport::SetProgressCallback(TransportProgressCallback callback)
	{
		std::lock_guard<std::mutex> lock(m_impl->progressMutex);
		m_impl->progressCallback = std::move(callback);
	}

	void DepotTransport::SetLogCallback(TransportLogCallback callback)
	{
		m_impl->logCallback = std::move(callback);
	}

	void DepotTransport::Cancel()
	{
		m_impl->cancelled.store(true);
	}

	bool DepotTransport::IsCancelled() const
	{
		return m_impl->cancelled.load();
	}

	void DepotTransport::Pause()
	{
		m_impl->paused.store(true);
	}

	void DepotTransport::Resume()
	{
		m_impl->paused.store(false);
	}

	bool DepotTransport::IsPaused() const
	{
		return m_impl->paused.load();
	}

	bool DepotTransport::Run(const DepotTransportConfig& config, DepotTransportResult& result, std::string* error)
	{
		result = DepotTransportResult {};
		m_impl->cancelled.store(false);

		if (config.appId == 0 || config.depotId == 0)
		{
			if (error)
				*error = "A valid AppID and DepotID are required";
			return false;
		}
		if (config.refreshToken.empty())
		{
			if (error)
				*error = "A Steam refresh token is required";
			return false;
		}
		if (config.targetDirectory.empty())
		{
			if (error)
				*error = "A depot target directory is required";
			return false;
		}

		std::error_code fsError;
		std::filesystem::create_directories(config.targetDirectory, fsError);
		if (fsError)
		{
			if (error)
				*error = "Failed to create the depot target directory";
			return false;
		}

		// ------------------------------------------------------------------
		// Phase 1: connect to the Steam CM and log on.
		// ------------------------------------------------------------------
		CmClientConfig cmConfig;
		cmConfig.host = CmClientConfig::DefaultHost;
		cmConfig.port = CmClientConfig::DefaultPort;
		cmConfig.accountName = config.accountName;
		cmConfig.refreshToken = config.refreshToken;
		cmConfig.streamFactory = config.streamFactory;
		cmConfig.sessionKeyForTesting = config.sessionKeyForTesting;
		cmConfig.machineId = config.machineId;
		cmConfig.machineName = config.machineName;
		cmConfig.log = m_impl->logCallback;

		SteamCmClient cm;
		std::string cmError;
		m_impl->Log("Connecting to the Steam content manager");
		if (!cm.Connect(cmConfig, &cmError))
		{
			if (error)
				*error = "Failed to connect to the Steam content manager: " + cmError;
			return false;
		}

		m_impl->Log("Logging on to Steam");
		bool logOnSucceeded = false;
		std::string firstAttemptError;
		std::string firstServerError;
		const auto rememberAttemptError = [&](const std::string& attemptError)
		{
			if (firstAttemptError.empty())
				firstAttemptError = attemptError;
			if (firstServerError.empty() && attemptError.find("EResult ") != std::string::npos)
				firstServerError = attemptError;
		};
		for (std::uint32_t attempt = 1; attempt <= 3; ++attempt)
		{
			if (attempt > 1)
			{
				// A rejected logon can close the CM connection. Retry only after a
				// fresh connection and channel-encryption handshake.
				cm.Disconnect();
				cmError.clear();
				m_impl->Log("Reconnecting to the Steam content manager before logon attempt " + std::to_string(attempt));
				if (!cm.Connect(cmConfig, &cmError))
				{
					rememberAttemptError(cmError);
					m_impl->Log("Steam CM reconnect before logon attempt " + std::to_string(attempt) + " failed: " + cmError);
					if (attempt < 3)
						std::this_thread::sleep_for(std::chrono::milliseconds(500 * (attempt - 1)));
					continue;
				}
			}

			cmError.clear();
			if (cm.LogOn(&cmError))
			{
				logOnSucceeded = true;
				break;
			}

			rememberAttemptError(cmError);
			m_impl->Log("Steam logon attempt " + std::to_string(attempt) + " failed: " + cmError);
			if (attempt < 3)
				std::this_thread::sleep_for(std::chrono::milliseconds(500 * attempt));
		}
		if (!logOnSucceeded)
		{
			cm.Disconnect();
			const std::string preservedError =
				!firstServerError.empty() ? firstServerError : (!firstAttemptError.empty() ? firstAttemptError : cmError);
			m_impl->Log("Steam logon failed; original error: " + preservedError);
			if (error)
				*error = "Steam logon failed: " + preservedError;
			return false;
		}

		// The heartbeat interval comes from the logon response. A dedicated
		// thread keeps the session alive while the chunks are downloaded.
		std::atomic<bool> heartbeatRunning {true};
		std::thread heartbeatThread;
		const std::uint32_t heartbeatInterval = cm.HeartbeatIntervalMs();
		if (heartbeatInterval > 0)
		{
			heartbeatThread = std::thread(
				[&cm, &heartbeatRunning, heartbeatInterval]()
				{
					while (heartbeatRunning.load())
					{
						for (std::uint32_t slept = 0; slept < heartbeatInterval && heartbeatRunning.load(); slept += 100)
						{
							std::this_thread::sleep_for(std::chrono::milliseconds(100));
						}
						if (!heartbeatRunning.load())
							break;
						cm.SendHeartbeat();
					}
				});
		}

		// A guard so the heartbeat thread is always stopped and the CM is
		// always disconnected, even on the early return paths.
		struct SessionGuard
		{
			SteamCmClient* cm = nullptr;
			std::atomic<bool>* running = nullptr;
			std::thread* thread = nullptr;
			~SessionGuard()
			{
				if (running)
					running->store(false);
				if (thread && thread->joinable())
					thread->join();
				if (cm)
					cm->Disconnect();
			}
		} guard {&cm, &heartbeatRunning, &heartbeatThread};

		// ------------------------------------------------------------------
		// Phase 2: PICS product info (app id -> depots -> manifest id).
		// ------------------------------------------------------------------
		m_impl->Log("Requesting product info for app " + std::to_string(config.appId));
		ProductInfo productInfo;
		if (!cm.GetProductInfo(config.appId, productInfo, &cmError))
		{
			if (error)
				*error = "Failed to read the Steam product info: " + cmError;
			return false;
		}

		const DepotInfo* selectedDepot = nullptr;
		for (const DepotInfo& depot : productInfo.depots)
		{
			if (depot.depotId == config.depotId)
			{
				selectedDepot = &depot;
				break;
			}
		}
		if (!selectedDepot)
		{
			if (error)
				*error = "Depot " + std::to_string(config.depotId) + " is not part of app " + std::to_string(config.appId);
			return false;
		}
		if (selectedDepot->manifestId == 0)
		{
			if (error)
				*error = "Steam did not report a manifest id for depot " + std::to_string(config.depotId);
			return false;
		}
		result.manifestGid = selectedDepot->manifestId;

		// ------------------------------------------------------------------
		// Phase 3: the depot decryption key.
		// ------------------------------------------------------------------
		std::vector<std::uint8_t> depotKey;
		if (!config.depotKeyHex.empty())
		{
			if (!HexToBytes(config.depotKeyHex, depotKey) || depotKey.size() != Crypto::kAesKeySize)
			{
				if (error)
					*error = "The configured depot key is not a valid 32 byte key";
				return false;
			}
		}
		else
		{
			m_impl->Log("Requesting the depot decryption key");
			DepotKeyResult keyResult;
			if (!cm.GetDepotDecryptionKey(config.appId, config.depotId, keyResult, &cmError))
			{
				if (error)
					*error = "Failed to obtain the depot decryption key: " + cmError;
				return false;
			}
			depotKey = std::move(keyResult.key);
		}

		// ------------------------------------------------------------------
		// Phase 4: the CDN server list, manifest request code and auth token.
		// ------------------------------------------------------------------
		m_impl->Log("Resolving the Steam content delivery network");
		std::vector<CdnServer> servers;
		if (!cm.GetServersForSteamPipe(servers, &cmError))
		{
			// The content server directory is not strictly required: the
			// public CDN host works without a request code on most depots.
			m_impl->Log("Content server directory unavailable, falling back to the public CDN");
		}

		std::string cdnHost {kDefaultCdnHost};
		std::string cdnVHost {kDefaultCdnHost};
		for (const CdnServer& server : servers)
		{
			if (server.type == "SteamCore" || server.type == "Steam")
			{
				if (!server.vhost.empty())
				{
					cdnVHost = server.vhost;
					cdnHost = server.host.empty() ? server.vhost : server.host;
					break;
				}
			}
		}

		std::uint64_t manifestRequestCode = 0;
		if (!cm.GetManifestRequestCode(config.appId, config.depotId, selectedDepot->manifestId, manifestRequestCode, &cmError))
		{
			if (error)
				*error = "Failed to obtain the depot manifest request code: " + cmError;
			return false;
		}

		CdnAuth auth;
		if (!cm.GetCdnAuthToken(config.appId, config.depotId, cdnHost, auth, &cmError))
		{
			m_impl->Log("No CDN auth token was issued, continuing without one");
		}

		// ------------------------------------------------------------------
		// Phase 5: download and parse the depot manifest.
		// ------------------------------------------------------------------
		CdnClientConfig cdnConfig;
		cdnConfig.host = cdnHost;
		cdnConfig.vhost = cdnVHost;
		cdnConfig.appId = config.appId;
		cdnConfig.depotId = config.depotId;
		cdnConfig.manifestRequestCode = manifestRequestCode;
		cdnConfig.authToken = auth.token;
		cdnConfig.httpClientFactory = config.httpClientFactory;

		SteamCdnClient cdn;
		if (!cdn.Configure(cdnConfig, &cmError))
		{
			if (error)
				*error = "Failed to configure the Steam CDN client: " + cmError;
			return false;
		}

		m_impl->Log("Downloading the depot manifest");
		std::vector<std::uint8_t> manifestData;
		if (!cdn.DownloadManifest(selectedDepot->manifestId, manifestData, &cmError))
		{
			if (error)
				*error = "Failed to download the depot manifest: " + cmError;
			return false;
		}

		DepotManifest manifest;
		if (!ManifestParser::Parse(manifestData.data(), manifestData.size(), manifest, &cmError))
		{
			if (error)
				*error = "Failed to parse the depot manifest: " + cmError;
			return false;
		}
		if (manifest.filenamesEncrypted)
		{
			if (!ManifestParser::DecryptFileNames(manifest, depotKey.data(), depotKey.size(), &cmError))
			{
				if (error)
					*error = "Failed to decrypt the depot file names: " + cmError;
				return false;
			}
		}
		if (manifest.files.empty())
		{
			if (error)
				*error = "The depot manifest does not contain any files";
			return false;
		}

		// ------------------------------------------------------------------
		// Phase 6: download and transform the chunks, then write the files.
		// ------------------------------------------------------------------
		// Group the chunks by file so each file can be assembled in order.
		std::uint64_t totalBytes = 0;
		for (const ManifestFile& file : manifest.files)
			totalBytes += file.totalSize;

		{
			std::lock_guard<std::mutex> lock(m_impl->progressMutex);
			m_impl->progress.totalBytes = totalBytes;
			m_impl->progress.totalChunks = manifest.allChunks.size();
		}
		m_impl->ReportProgress();

		// Spool chunks to temporary files to avoid unbounded memory usage.
		// Each transformed chunk is written to a file named by its SHA256 hash.
		// This keeps memory usage bounded regardless of depot size.
		std::filesystem::path chunkSpoolDir = std::filesystem::path(config.targetDirectory) / ".northstar_chunks";
		std::filesystem::create_directories(chunkSpoolDir, fsError);
		if (fsError)
		{
			if (error)
				*error = "Failed to create chunk spool directory";
			return false;
		}

		auto chunkPath = [&](const std::string& key) -> std::filesystem::path
		{
			return chunkSpoolDir / (key + ".chunk");
		};

		const std::uint32_t workerCount = std::max<std::uint32_t>(1, std::min<std::uint32_t>(config.maxWorkers, kMaxTransportWorkers));
		std::atomic<std::size_t> nextChunk {0};
		std::atomic<bool> failed {false};
		std::mutex errorMutex;
		std::string workerError;

		auto downloadChunk = [&](const ManifestChunk& chunk) -> bool
		{
			const std::string key = ToHexString(chunk.sha);
			const std::filesystem::path chunkFile = chunkPath(key);

			// Check if chunk already exists on disk
			if (std::filesystem::exists(chunkFile, fsError) && !fsError)
				return true;

			std::vector<std::uint8_t> encrypted;
			{
				std::lock_guard<std::mutex> lock(errorMutex);
				if (!cdn.DownloadChunk(chunk.sha.data(), chunk.sha.size(), encrypted, &workerError))
					return false;
			}

			TransformedChunk transformed;
			{
				std::lock_guard<std::mutex> lock(errorMutex);
				if (!ChunkTransformer::Transform(
						encrypted.data(),
						encrypted.size(),
						depotKey.data(),
						depotKey.size(),
						chunk.uncompressedSize,
						chunk.checksum,
						true,
						transformed,
						&workerError))
				{
					return false;
				}
			}

			// Write transformed chunk to temp file atomically
			std::filesystem::path tempFile = chunkFile;
			tempFile += ".tmp";
			{
				std::ofstream out(tempFile, std::ios::binary | std::ios::trunc);
				if (!out || !out.write(reinterpret_cast<const char*>(transformed.data.data()), static_cast<std::streamsize>(transformed.data.size())).flush())
				{
					std::filesystem::remove(tempFile, fsError);
					return false;
				}
			}
			std::filesystem::rename(tempFile, chunkFile, fsError);
			if (fsError)
			{
				std::filesystem::remove(tempFile, fsError);
				return false;
			}
			return true;
		};

		const std::size_t totalChunks = manifest.allChunks.size();
		auto worker = [&]()
		{
			while (!failed.load() && !m_impl->cancelled.load())
			{
				// Check for pause - wait with short sleeps
				while (m_impl->paused.load() && !failed.load() && !m_impl->cancelled.load())
				{
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
				if (failed.load() || m_impl->cancelled.load())
					break;
				const std::size_t index = nextChunk.fetch_add(1);
				if (index >= totalChunks)
					break;
				if (!downloadChunk(manifest.allChunks[index]))
				{
					failed.store(true);
					break;
				}
				{
					std::lock_guard<std::mutex> lock(m_impl->progressMutex);
					++m_impl->progress.chunksCompleted;
				}
				m_impl->ReportProgress();
			}
		};

		m_impl->Log("Downloading " + std::to_string(totalChunks) + " depot chunks");
		{
			std::lock_guard<std::mutex> lock(m_impl->progressMutex);
			m_impl->progress.activeWorkers = workerCount;
		}
		m_impl->ReportProgress();

		std::vector<std::thread> workers;
		workers.reserve(workerCount);
		for (std::uint32_t index = 0; index < workerCount; ++index)
			workers.emplace_back(worker);
		for (std::thread& thread : workers)
			thread.join();

		{
			std::lock_guard<std::mutex> lock(m_impl->progressMutex);
			m_impl->progress.activeWorkers = 0;
		}
		m_impl->ReportProgress();

		if (m_impl->cancelled.load())
		{
			if (error)
				*error = "The depot download was cancelled";
			return false;
		}
		if (failed.load())
		{
			if (error)
				*error = "Failed to download the depot chunks: " + workerError;
			return false;
		}

		// Write the files by reading chunks from spool directory.
		for (const ManifestFile& file : manifest.files)
		{
			if (m_impl->cancelled.load())
			{
				if (error)
					*error = "The depot download was cancelled";
				return false;
			}
			if (file.linkTarget.empty() && file.chunks.empty())
				continue;

			std::string relativePath;
			std::string pathError;
			if (!SanitizeRelativePath(file.fileName, relativePath, &pathError))
			{
				if (error)
					*error = pathError;
				return false;
			}

			const std::filesystem::path target = std::filesystem::path(config.targetDirectory) / std::filesystem::path(relativePath);
			std::filesystem::create_directories(target.parent_path(), fsError);
			if (fsError)
			{
				if (error)
					*error = "Failed to create the depot output directory";
				return false;
			}

			std::ofstream output(target, std::ios::binary | std::ios::trunc);
			if (!output)
			{
				if (error)
					*error = "Failed to open the depot output file";
				return false;
			}

			std::uint64_t written = 0;
			for (const ManifestChunk& chunk : file.chunks)
			{
				const std::string key = ToHexString(chunk.sha);
				const std::filesystem::path chunkFile = chunkPath(key);

				if (!std::filesystem::exists(chunkFile, fsError) || fsError)
				{
					if (error)
						*error = "Missing chunk " + key + " for file " + relativePath;
					return false;
				}

				std::ifstream chunkInput(chunkFile, std::ios::binary);
				if (!chunkInput)
				{
					if (error)
						*error = "Failed to open chunk " + key + " for file " + relativePath;
					return false;
				}

				// Stream chunk data directly to output file
				constexpr std::size_t kCopyBufferSize = 64 * 1024;
				std::vector<char> copyBuffer(kCopyBufferSize);
				while (chunkInput)
				{
					chunkInput.read(copyBuffer.data(), static_cast<std::streamsize>(copyBuffer.size()));
					std::streamsize bytesRead = chunkInput.gcount();
					if (bytesRead > 0)
					{
						output.write(copyBuffer.data(), bytesRead);
						if (!output)
						{
							if (error)
								*error = "Failed to write chunk for " + relativePath;
							return false;
						}

						{
							std::lock_guard<std::mutex> lock(m_impl->progressMutex);
							m_impl->progress.bytesDownloaded += static_cast<std::uint64_t>(bytesRead);
						}
						m_impl->ReportProgress();
					}
				}
				written += chunk.uncompressedSize; // Track expected size
			}
			output.close();

			if (written != file.totalSize)
			{
				if (error)
					*error = "A depot output file has an unexpected size";
				return false;
			}
			++result.filesWritten;
		}

		m_impl->ReportProgress();

		result.bytesDownloaded = m_impl->progress.bytesDownloaded;
		result.chunksDownloaded = m_impl->progress.chunksCompleted;
		m_impl->Log("Depot transfer complete");
		return true;
	}

} // namespace NS::Steam
