#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace northstar::uwp
{
	struct StorageCandidate
	{
		std::string path;
		uint64_t availableBytes = 0;
		bool available = false;
	};

	// Fast root scan only: no recursive game-file traversal and no copying.
	// D:\DevelopmentFiles covers Xbox Dev Mode; E:-H: covers Cemu-UWP's USB route.
	std::vector<StorageCandidate> ScanStorageCandidates();
	uint64_t AvailableStorageBytes(std::string const& path);
} // namespace northstar::uwp
