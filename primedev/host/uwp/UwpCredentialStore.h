#pragma once

#include "UwpLauncherConfig.h"
#include "LogUploadPolicy.h"

#include <optional>
#include <string>

namespace northstar::uwp
{
	// PasswordVault protects token material at rest and across packaged app
	// restarts. Only non-secret storage paths and FutureAccessList grants are
	// written as plain LocalState configuration.
	class CredentialStore
	{
	public:
		Credential LoadEaCredential();
		SteamCredentials LoadSteamCredentials();
		void SaveEaCredential(Credential const& credential);
		void SaveSteamCredentials(SteamCredentials const& credentials);
		std::optional<StorageSelection> LoadStorageSelection();
		void SaveStorageSelection(StorageSelection const& selection);
		std::optional<DiagnosticsSelection> LoadDiagnosticsSelection();
		void SaveDiagnosticsSelection(DiagnosticsSelection const& selection);
		LogUploadSettings LoadLogUploadSettings();
		void SaveLogUploadSettings(LogUploadSettings const& settings);
		void SaveLogsBearerToken(std::string_view token);
		std::string LocalStatePath() const;
	};
} // namespace northstar::uwp
