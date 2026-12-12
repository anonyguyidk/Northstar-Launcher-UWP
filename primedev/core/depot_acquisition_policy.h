#pragma once

// Platform-independent depot acquisition policy for Titanfall 2 Steam depots.
//
// This header is intentionally free of Windows/WinRT includes so the policy
// can be compiled and unit tested with a normal host compiler. The platform
// backend that performs actual Steam depot downloads lives in
// uwp_depot_downloader.cpp under NORTHSTAR_UWP_STORAGE_APPCONTAINER.
//
// What this policy does NOT do:
//   * It does not implement any network protocol or Steam client interaction.
//     It only defines constants, validation rules, and state transitions.
//   * It does not track every byte downloaded. Only explicit reservations
//     made through DepotGuard::TryReserve are accounted for.
//   * It does not claim any Xbox/Xbox Series X|S runtime behaviour. The real
//     values reported by the platform are [Needs Verification].

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace NS::Depot
{
	inline constexpr uint64_t kMiB = 1024ull * 1024ull;
	inline constexpr uint64_t kGiB = 1024ull * kMiB;

	// Titanfall 2 Steam identifiers
	inline constexpr uint32_t kTitanfall2AppId = 1237970u;
	inline constexpr uint32_t kTitanfall2CoreDepotId = 1237971u;

	// Disk space requirements
	inline constexpr uint64_t kMinDepotSizeBytes = 45ull * kGiB; // ~45 GB base depot
	inline constexpr uint64_t kDepotHeadroomBytes = 5ull * kGiB; // +5 GB headroom
	inline constexpr uint64_t kRequiredDiskSpaceBytes = kMinDepotSizeBytes + kDepotHeadroomBytes;

	// In-flight buffer caps aligned with Slice 4 ~5 GiB memory guard
	// Slice 4 reserves 64 MiB and caps at ~5 GiB; we allow up to 64 MiB
	// total in-flight across max 4 workers.
	inline constexpr uint64_t kMaxInFlightBytes = 64 * kMiB;
	inline constexpr uint32_t kMaxConcurrentWorkers = 4u;
	inline constexpr uint64_t kPerWorkerBufferCap = kMaxInFlightBytes / kMaxConcurrentWorkers; // 16 MiB each

	// Chunk configuration
	inline constexpr uint64_t kDefaultChunkSize = 16 * kMiB;
	inline constexpr uint64_t kMinChunkSize = 1 * kMiB;
	inline constexpr uint64_t kMaxChunkSize = 64 * kMiB;

	// Resume manifest version
	inline constexpr uint32_t kManifestVersion = 1u;

	// Depot acquisition states
	enum class AcquisitionState
	{
		Idle = 0,
		ValidatingDiskSpace,
		FetchingManifest,
		Downloading,
		Paused,
		VerifyingIntegrity,
		Complete,
		Failed,
		Cancelled
	};

	inline const char* ToString(AcquisitionState state)
	{
		switch (state)
		{
		case AcquisitionState::Idle:
			return "Idle";
		case AcquisitionState::ValidatingDiskSpace:
			return "ValidatingDiskSpace";
		case AcquisitionState::FetchingManifest:
			return "FetchingManifest";
		case AcquisitionState::Downloading:
			return "Downloading";
		case AcquisitionState::Paused:
			return "Paused";
		case AcquisitionState::VerifyingIntegrity:
			return "VerifyingIntegrity";
		case AcquisitionState::Complete:
			return "Complete";
		case AcquisitionState::Failed:
			return "Failed";
		case AcquisitionState::Cancelled:
			return "Cancelled";
		}
		return "Unknown";
	}

	// Valid state transitions (from -> allowed to)
	inline bool IsValidTransition(AcquisitionState from, AcquisitionState to)
	{
		switch (from)
		{
		case AcquisitionState::Idle:
			return to == AcquisitionState::ValidatingDiskSpace || to == AcquisitionState::Cancelled;
		case AcquisitionState::ValidatingDiskSpace:
			return to == AcquisitionState::FetchingManifest || to == AcquisitionState::Failed || to == AcquisitionState::Cancelled;
		case AcquisitionState::FetchingManifest:
			return to == AcquisitionState::Downloading || to == AcquisitionState::Failed || to == AcquisitionState::Cancelled;
		case AcquisitionState::Downloading:
			return to == AcquisitionState::Paused || to == AcquisitionState::VerifyingIntegrity || to == AcquisitionState::Failed ||
				   to == AcquisitionState::Cancelled;
		case AcquisitionState::Paused:
			return to == AcquisitionState::Downloading || to == AcquisitionState::Cancelled;
		case AcquisitionState::VerifyingIntegrity:
			return to == AcquisitionState::Complete || to == AcquisitionState::Failed || to == AcquisitionState::Cancelled;
		case AcquisitionState::Complete:
			return to == AcquisitionState::Idle;
		case AcquisitionState::Failed:
			return to == AcquisitionState::Idle || to == AcquisitionState::ValidatingDiskSpace;
		case AcquisitionState::Cancelled:
			return to == AcquisitionState::Idle;
		}
		return false;
	}

	// Chunk resume state
	struct ChunkResumeState
	{
		uint64_t chunkIndex = 0;
		uint64_t bytesReceived = 0;
		uint64_t chunkSize = 0;
		uint32_t manifestVersion = kManifestVersion;
		uint64_t totalDepotSize = 0;
		std::string depotId; // String form for JSON serialization
		std::string lastUpdatedIso8601; // ISO 8601 timestamp
	};

	// Depot manifest (minimal, for resume support)
	struct DepotManifest
	{
		uint32_t version = kManifestVersion;
		uint32_t depotId = kTitanfall2CoreDepotId;
		uint64_t totalSize = kMinDepotSizeBytes;
		uint64_t chunkSize = kDefaultChunkSize;
		uint64_t chunkCount = 0;
		std::string sha256RootHash; // Merkle root for integrity verification
	};

	// Guard decision for in-flight buffer reservations
	struct GuardDecision
	{
		bool bAllow = false;
		bool bWarn = false;
		AcquisitionState CurrentState = AcquisitionState::Idle;
		uint64_t InFlightBytes = 0;
		uint64_t AvailableBytes = 0;
		uint32_t ActiveWorkers = 0;
	};

	// Evaluates a buffer reservation request against in-flight caps.
	inline GuardDecision EvaluateBufferReservation(
		uint64_t requestedBytes,
		uint64_t currentInFlightBytes,
		uint32_t currentWorkers,
		AcquisitionState currentState,
		[[maybe_unused]] const DepotManifest* manifest = nullptr)
	{
		GuardDecision decision {};
		decision.CurrentState = currentState;
		decision.InFlightBytes = currentInFlightBytes;
		decision.ActiveWorkers = currentWorkers;

		// Only allow reservations in Downloading state
		if (currentState != AcquisitionState::Downloading)
		{
			decision.bAllow = false;
			decision.AvailableBytes = 0;
			return decision;
		}

		// Check worker limit
		if (currentWorkers >= kMaxConcurrentWorkers)
		{
			decision.bAllow = false;
			decision.AvailableBytes = 0;
			decision.bWarn = true;
			return decision;
		}

		// Check per-worker cap
		if (requestedBytes > kPerWorkerBufferCap)
		{
			decision.bAllow = false;
			decision.AvailableBytes = (currentInFlightBytes < kMaxInFlightBytes) ? (kMaxInFlightBytes - currentInFlightBytes) : 0;
			decision.bWarn = true;
			return decision;
		}

		// Check total in-flight cap
		if (currentInFlightBytes + requestedBytes > kMaxInFlightBytes)
		{
			decision.bAllow = false;
			decision.AvailableBytes = (currentInFlightBytes < kMaxInFlightBytes) ? (kMaxInFlightBytes - currentInFlightBytes) : 0;
			decision.bWarn = true;
			return decision;
		}

		// Reservation allowed
		decision.bAllow = true;
		decision.AvailableBytes = kMaxInFlightBytes - currentInFlightBytes - requestedBytes;
		return decision;
	}

	// Validates available disk space for depot acquisition.
	// Returns true if sufficient space exists, false otherwise.
	inline bool ValidateDiskSpace(uint64_t availableBytes, uint64_t requiredBytes = kRequiredDiskSpaceBytes)
	{
		return availableBytes >= requiredBytes;
	}

	// Steam credential redaction helpers (platform-independent)
	inline std::string RedactSteamCredential(std::string_view credential)
	{
		return credential.empty() ? std::string {"[missing]"} : std::string {"[redacted]"};
	}

	inline std::string RedactSteamAuthTicket(std::string_view ticket)
	{
		if (ticket.empty())
			return std::string {"[missing]"};
		if (ticket.size() < 8)
			return std::string {"[redacted]"};
		// Show first 4 and last 4 characters
		return std::string(ticket.substr(0, 4)) + "..." + std::string(ticket.substr(ticket.size() - 4));
	}

	inline std::string RedactDepotKey(std::string_view key)
	{
		if (key.empty())
			return std::string {"[missing]"};
		if (key.size() < 8)
			return std::string {"[redacted]"};
		// Show first 4 and last 4 characters
		return std::string(key.substr(0, 4)) + "..." + std::string(key.substr(key.size() - 4));
	}

	inline std::string RedactManifestEntry(std::string_view entry)
	{
		// Redact any field that could contain credential material
		return entry.empty() ? std::string {"[missing]"} : std::string {"[redacted]"};
	}

	// General log redaction - redacts common credential patterns
	inline std::string RedactForLog(std::string_view input)
	{
		std::string result(input);
		// Redact steamAuthTicket=VALUE patterns
		size_t pos = 0;
		while ((pos = result.find("steamAuthTicket=", pos)) != std::string::npos)
		{
			size_t eqPos = pos + 16;
			size_t endPos = result.find_first_of("& \t\n\r", eqPos);
			if (endPos == std::string::npos)
				endPos = result.size();
			if (endPos > eqPos)
			{
				std::string ticket = result.substr(eqPos, endPos - eqPos);
				std::string redacted = RedactSteamAuthTicket(ticket);
				result.replace(eqPos, endPos - eqPos, redacted);
				pos = eqPos + redacted.size();
			}
			else
			{
				pos = endPos;
			}
		}
		// Redact depotKey=VALUE patterns
		pos = 0;
		while ((pos = result.find("depotKey=", pos)) != std::string::npos)
		{
			size_t eqPos = pos + 9;
			size_t endPos = result.find_first_of("& \t\n\r", eqPos);
			if (endPos == std::string::npos)
				endPos = result.size();
			if (endPos > eqPos)
			{
				std::string key = result.substr(eqPos, endPos - eqPos);
				std::string redacted = RedactDepotKey(key);
				result.replace(eqPos, endPos - eqPos, redacted);
				pos = eqPos + redacted.size();
			}
			else
			{
				pos = endPos;
			}
		}
		return result;
	}

	// JSON credential redaction
	inline std::string RedactJsonCredentials(std::string_view json)
	{
		std::string result(json);
		// Redact "steamAuthTicket": "VALUE"
		size_t pos = 0;
		const std::string steamAuthTicketKey = "\"steamAuthTicket\"";
		const std::string depotKeyKey = "\"depotKey\"";
		while ((pos = result.find(steamAuthTicketKey, pos)) != std::string::npos)
		{
			size_t colonPos = result.find(':', pos);
			if (colonPos != std::string::npos)
			{
				size_t quotePos = result.find('"', colonPos + 1);
				if (quotePos != std::string::npos)
				{
					size_t endQuotePos = result.find('"', quotePos + 1);
					if (endQuotePos != std::string::npos)
					{
						std::string ticket = result.substr(quotePos + 1, endQuotePos - quotePos - 1);
						std::string redacted = RedactSteamAuthTicket(ticket);
						result.replace(quotePos + 1, endQuotePos - quotePos - 1, redacted);
						pos = quotePos + 1 + redacted.size();
					}
					else
					{
						pos = endQuotePos;
					}
				}
				else
				{
					pos = colonPos;
				}
			}
			else
			{
				pos += steamAuthTicketKey.size();
			}
		}
		// Redact "depotKey": "VALUE"
		pos = 0;
		while ((pos = result.find(depotKeyKey, pos)) != std::string::npos)
		{
			size_t colonPos = result.find(':', pos);
			if (colonPos != std::string::npos)
			{
				size_t quotePos = result.find('"', colonPos + 1);
				if (quotePos != std::string::npos)
				{
					size_t endQuotePos = result.find('"', quotePos + 1);
					if (endQuotePos != std::string::npos)
					{
						std::string key = result.substr(quotePos + 1, endQuotePos - quotePos - 1);
						std::string redacted = RedactDepotKey(key);
						result.replace(quotePos + 1, endQuotePos - quotePos - 1, redacted);
						pos = quotePos + 1 + redacted.size();
					}
					else
					{
						pos = endQuotePos;
					}
				}
				else
				{
					pos = colonPos;
				}
			}
			else
			{
				pos += depotKeyKey.size();
			}
		}
		return result;
	}


	// Checked multiplication for chunk calculations
	inline bool CheckedMultiply(uint64_t count, uint64_t size, uint64_t& result)
	{
		if (count != 0 && size > UINT64_MAX / count)
			return false;

		result = count * size;
		return true;
	}

	// Chunk count from total size and chunk size
	inline uint64_t ComputeChunkCount(uint64_t totalSize, uint64_t chunkSize)
	{
		if (chunkSize == 0)
			return 0;
		return (totalSize + chunkSize - 1) / chunkSize;
	}

} // namespace NS::Depot
