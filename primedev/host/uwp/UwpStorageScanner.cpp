#include "UwpStorageScanner.h"

#include <array>
#include <filesystem>

namespace northstar::uwp
{
	uint64_t AvailableStorageBytes(std::string const& path)
	{
		std::error_code error;
		const auto info = std::filesystem::space(path, error);
		return error ? 0 : info.available;
	}

	std::vector<StorageCandidate> ScanStorageCandidates()
	{
		std::vector<StorageCandidate> candidates;
		const std::array<std::string, 7> roots = {
			"D:\\DevelopmentFiles", "E:\\", "F:\\", "G:\\", "H:\\", "I:\\", "J:\\"};
		for (const auto& root : roots)
		{
			std::error_code error;
			if (!std::filesystem::is_directory(root, error) || error)
				continue;
			StorageCandidate candidate;
			candidate.path = root;
			candidate.availableBytes = AvailableStorageBytes(root);
			candidate.available = candidate.availableBytes > 0;
			candidates.push_back(std::move(candidate));
		}
		return candidates;
	}
} // namespace northstar::uwp
