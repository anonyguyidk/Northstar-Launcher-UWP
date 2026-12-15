#pragma once

// Testable streaming chunk downloader seam for UWP Steam depot acquisition.
//
// This header defines a pure virtual interface for chunk downloading with
// resume manifest state persistence in UWP LocalState. No actual network
// implementation is provided here - concrete implementations are supplied
// by the platform backend (e.g., Steam client integration, DepotDownloader
// library, or test doubles).
//
// Platform-independent interface (no Windows/WinRT includes in this header).
// The UWP-specific implementation in uwp_depot_downloader.cpp handles
// Windows.Storage APIs under NORTHSTAR_UWP_STORAGE_APPCONTAINER.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <filesystem>

#include "depot_acquisition_policy.h"

namespace NS::Depot
{
	// Forward declarations
	struct DownloadProgress;
	struct ChunkInfo;
	struct ResumeManifest;

	// Callback signatures for async operations
	using ProgressCallback = std::function<void(const DownloadProgress&)>;
	using CompletionCallback = std::function<void(AcquisitionState, std::string_view errorMessage)>;
	using ChunkReadyCallback = std::function<void(uint64_t chunkIndex, const std::vector<uint8_t>& data)>;
	using DiagnosticCallback = std::function<void(std::string_view message)>;

	// Download progress information
	struct DownloadProgress
	{
		AcquisitionState state = AcquisitionState::Idle;
		uint64_t bytesDownloaded = 0;
		uint64_t totalBytes = 0;
		uint64_t currentChunkIndex = 0;
		uint64_t totalChunks = 0;
		uint32_t activeWorkers = 0;
		uint64_t currentSpeedBps = 0; // bytes per second
		uint64_t etaSeconds = 0; // estimated seconds remaining (UINT64_MAX = unknown)
		std::string currentError; // Redacted if contains credentials
		std::string lastUpdatedIso8601;
	};

	// Chunk metadata for manifest
	struct ChunkInfo
	{
		uint64_t index = 0;
		uint64_t offset = 0;
		uint64_t size = 0;
		std::string sha256Hash; // Expected hash for integrity
		std::string sha256PartialHash; // Hash of received bytes (for resume)
		uint64_t bytesReceived = 0;
		bool verified = false;
	};

	// Resume manifest persisted to UWP LocalState
	struct ResumeManifest
	{
		uint32_t version = kManifestVersion;
		uint32_t depotId = kTitanfall2CoreDepotId;
		uint64_t totalDepotSize = 0;
		uint64_t chunkSize = kDefaultChunkSize;
		uint64_t chunksCompleted = 0;
		std::vector<ChunkInfo> chunks;
		std::string depotRootHash; // Merkle root for full verification
		std::string lastUpdatedIso8601;
		std::string steamAuthTicketRedacted; // Always redacted in storage
		std::string depotKeyRedacted; // Always redacted in storage
	};

	// Pure virtual interface for depot chunk downloading
	class IUwpDepotDownloader
	{
	public:
		virtual ~IUwpDepotDownloader() = default;

		// Initializes the downloader with depot parameters.
		// Must be called before any other method.
		// Returns empty optional on success, error message on failure.
		virtual std::optional<std::string> Initialize(
			uint32_t appId,
			uint32_t depotId,
			std::string_view steamAuthTicket, // Will be redacted in all logs
			std::string_view depotDecryptionKey, // Will be redacted in all logs
			std::string_view steamAccountName, // Steam account name for CM logon
			const ProgressCallback& progressCb,
			const CompletionCallback& completionCb) = 0;

		// Starts or resumes the download from the persisted manifest.
		// Returns empty optional on success, error message on failure.
		virtual std::optional<std::string> Start() = 0;

		// Pauses the download, persisting the resume manifest.
		// Returns empty optional on success, error message on failure.
		virtual std::optional<std::string> Pause() = 0;

		// Cancels the download and clears the resume manifest.
		// Returns empty optional on success, error message on failure.
		virtual std::optional<std::string> Cancel() = 0;

		// Gets the current download progress (thread-safe).
		virtual DownloadProgress GetProgress() const = 0;

		// Gets the current resume manifest for inspection/testing.
		virtual std::optional<ResumeManifest> GetResumeManifest() const = 0;

		// Verifies integrity of downloaded chunks against manifest.
		// Returns empty optional if all verified, error message on failure.
		virtual std::optional<std::string> VerifyIntegrity() = 0;

		// Optional diagnostic messages from the active transport.
		// Test doubles may ignore this; messages never include credential values.
		virtual void SetDiagnosticCallback(DiagnosticCallback callback) { (void)callback; }

		// Sets the maximum number of concurrent workers (1 to kMaxConcurrentWorkers).
		// Returns false if value is out of range.
		virtual bool SetMaxWorkers(uint32_t maxWorkers) = 0;

		// Sets the chunk size for future downloads (kMinChunkSize to kMaxChunkSize).
		// Returns false if value is out of range.
		virtual bool SetChunkSize(uint64_t chunkSize) = 0;

		// Checks if a resume manifest exists in storage.
		virtual bool HasResumeManifest() const = 0;

		// Clears the resume manifest from storage.
		// Returns empty optional on success, error message on failure.
		virtual std::optional<std::string> ClearResumeManifest() = 0;
	};

	// Factory function for creating the platform-specific implementation.
	// Returns nullptr if not available on current platform.
	// The returned instance is owned by the caller.
	std::unique_ptr<IUwpDepotDownloader> CreateUwpDepotDownloader(
		const std::filesystem::path& storageRoot, const ProgressCallback& progressCb, const CompletionCallback& completionCb);

	// Test double factory for unit testing (always available).
	std::unique_ptr<IUwpDepotDownloader>
	CreateTestDepotDownloader(const ProgressCallback& progressCb, const CompletionCallback& completionCb);

	// Resume manifest serialization (platform-independent)
	std::string SerializeResumeManifest(const ResumeManifest& manifest);
	std::optional<ResumeManifest> DeserializeResumeManifest(std::string_view json);

	// Credential redaction for logging (always applied before any output)
	std::string RedactForLog(std::string_view input);
	std::string RedactJsonCredentials(std::string_view json);

	// Progress formatting helpers (platform-independent)
	std::string FormatBytes(uint64_t bytes); // e.g., "1.23 GB" / "456 MB" / "789 kB"
	std::string FormatSpeed(uint64_t bytesPerSecond); // e.g., "12.5 MB/s"
	std::string FormatEta(uint64_t etaSeconds); // e.g., "2m 34s" / "1h 23m" / "calculating..."

} // namespace NS::Depot
