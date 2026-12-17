#pragma once

#include "UwpLauncherConfig.h"
#include "LogUploadPolicy.h"

#include <optional>
#include <string>
#include <string_view>

namespace northstar::uwp
{
	// DPAPI-backed credential store using Windows.Security.Cryptography.DataProtection.DataProtectionProvider
	// with "LOCAL=user" descriptor. Replaces PasswordVault for secret material (refresh tokens, auth tickets,
	// bearer tokens) while keeping non-secret config in LocalFolder files.
	class DpapiCredentialStore
	{
	public:
		DpapiCredentialStore() = default;

		// Load/Save Steam credentials (refresh token, auth ticket, account name) encrypted via DPAPI
		SteamCredentials LoadSteamCredentials();
		void SaveSteamCredentials(SteamCredentials const& credentials);

		// Load/Save EA credentials (remid, sid, bearer token) encrypted via DPAPI
		Credential LoadEaCredential();
		void SaveEaCredential(Credential const& credential);

		// Load/Save logs bearer token encrypted via DPAPI
		std::string LoadLogsBearerToken();
		void SaveLogsBearerToken(std::string_view token);

		// Clear all encrypted credentials (logout)
		void ClearCredentials();

		// Migration: attempt to decrypt existing PasswordVault secrets and re-encrypt via DPAPI
		// Returns true if migration succeeded for at least one credential
		bool MigrateFromPasswordVault();

		// LocalState path for non-secret configuration files
		std::string LocalStatePath() const;

	private:
		// Encrypt plaintext to DPAPI-protected buffer (LOCAL=user)
		std::optional<std::vector<uint8_t>> Protect(std::string_view plaintext) const;

		// Decrypt DPAPI-protected buffer to plaintext
		std::optional<std::string> Unprotect(std::vector<uint8_t> const& protectedData) const;

		// File I/O helpers for encrypted blobs in LocalState
		std::optional<std::vector<uint8_t>> ReadEncryptedBlob(std::wstring_view filename) const;
		void WriteEncryptedBlob(std::wstring_view filename, std::vector<uint8_t> const& blob) const;

		// Filenames for encrypted blobs in LocalState
		static constexpr std::wstring_view kSteamCredFile = L"northstar.steam.cred.dpapi";
		static constexpr std::wstring_view kEaCredFile = L"northstar.ea.cred.dpapi";
		static constexpr std::wstring_view kLogsBearerFile = L"northstar.logs.bearer.dpapi";
	};
} // namespace northstar::uwp
