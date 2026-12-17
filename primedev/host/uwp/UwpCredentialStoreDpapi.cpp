#include "UwpCredentialStoreDpapi.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Cryptography.h>
#include <winrt/Windows.Security.Cryptography.DataProtection.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Security.Credentials.h>

#include <string_view>

namespace northstar::uwp
{
	namespace
	{
		using winrt::Windows::Security::Cryptography::CryptographicBuffer;
		using winrt::Windows::Security::Cryptography::DataProtection::DataProtectionProvider;
		using winrt::Windows::Storage::ApplicationData;
		using winrt::Windows::Storage::CreationCollisionOption;
		using winrt::Windows::Storage::FileIO;
		using winrt::Windows::Storage::StorageFile;

		// PasswordVault resource names (for migration)
		constexpr std::wstring_view kEaResource = L"NorthstarLauncher.EA";
		constexpr std::wstring_view kSteamResource = L"NorthstarLauncher.Steam.Depot1237970";
		constexpr std::wstring_view kLogsResource = L"NorthstarLauncher.Diagnostics.Logs";

		std::string ReadPasswordVaultSecret(std::wstring_view resource, std::wstring_view name)
		{
			try
			{
				winrt::Windows::Security::Credentials::PasswordVault vault;
				const auto credential = vault.Retrieve(winrt::hstring(resource), winrt::hstring(name));
				return winrt::to_string(credential.Password());
			}
			catch (...)
			{
				return {};
			}
		}

		void RemovePasswordVaultSecret(std::wstring_view resource, std::wstring_view name)
		{
			try
			{
				winrt::Windows::Security::Credentials::PasswordVault vault;
				vault.Remove(vault.Retrieve(winrt::hstring(resource), winrt::hstring(name)));
			}
			catch (...)
			{
			}
		}

		std::string LocalFolderPath()
		{
			return winrt::to_string(ApplicationData::Current().LocalFolder().Path());
		}

		// Serialize SteamCredentials to a single string (JSON-like, but simple)
		std::string SerializeSteamCredentials(SteamCredentials const& cred)
		{
			return "authTicket=" + cred.authTicket + "\n"
				+ "depotKey=" + cred.depotKey + "\n"
				+ "accountName=" + cred.accountName + "\n";
		}

		SteamCredentials DeserializeSteamCredentials(std::string_view data)
		{
			SteamCredentials cred;
			std::size_t pos = 0;
			while (pos < data.size())
			{
				std::size_t nl = data.find('\n', pos);
				if (nl == std::string::npos) nl = data.size();
				std::string_view line = data.substr(pos, nl - pos);
				if (line.starts_with("authTicket=")) cred.authTicket = std::string(line.substr(11));
				else if (line.starts_with("depotKey=")) cred.depotKey = std::string(line.substr(9));
				else if (line.starts_with("accountName=")) cred.accountName = std::string(line.substr(12));
				pos = nl + 1;
			}
			return cred;
		}

		std::string SerializeEaCredential(Credential const& cred)
		{
			return "remid=" + cred.remid + "\n"
				+ "sid=" + cred.sid + "\n"
				+ "bearer_token=" + cred.bearer_token + "\n";
		}

		Credential DeserializeEaCredential(std::string_view data)
		{
			Credential cred;
			std::size_t pos = 0;
			while (pos < data.size())
			{
				std::size_t nl = data.find('\n', pos);
				if (nl == std::string::npos) nl = data.size();
				std::string_view line = data.substr(pos, nl - pos);
				if (line.starts_with("remid=")) cred.remid = std::string(line.substr(6));
				else if (line.starts_with("sid=")) cred.sid = std::string(line.substr(4));
				else if (line.starts_with("bearer_token=")) cred.bearer_token = std::string(line.substr(13));
				pos = nl + 1;
			}
			return cred;
		}
	} // namespace

	std::optional<std::vector<uint8_t>> DpapiCredentialStore::Protect(std::string_view plaintext) const
	{
		try
		{
			DataProtectionProvider provider(L"LOCAL=user");
			winrt::Windows::Storage::Streams::IBuffer input = CryptographicBuffer::ConvertStringToBinary(
				winrt::to_hstring(plaintext), winrt::Windows::Security::Cryptography::BinaryStringEncoding::Utf8);
			winrt::Windows::Storage::Streams::IBuffer protectedBuffer = provider.ProtectAsync(input).get();

			winrt::com_array<uint8_t> result(protectedBuffer.Length());
			CryptographicBuffer::CopyToByteArray(protectedBuffer, result);
			return std::vector<uint8_t>(result.begin(), result.end());
		}
		catch (...)
		{
			return std::nullopt;
		}
	}

	std::optional<std::string> DpapiCredentialStore::Unprotect(std::vector<uint8_t> const& protectedData) const
	{
		try
		{
			DataProtectionProvider provider;
			winrt::Windows::Storage::Streams::IBuffer input = CryptographicBuffer::CreateFromByteArray(
				winrt::array_view<const uint8_t>(protectedData));
			winrt::Windows::Storage::Streams::IBuffer unprotectedBuffer = provider.UnprotectAsync(input).get();

			return winrt::to_string(CryptographicBuffer::ConvertBinaryToString(
				winrt::Windows::Security::Cryptography::BinaryStringEncoding::Utf8, unprotectedBuffer));
		}
		catch (...)
		{
			return std::nullopt;
		}
	}

	std::optional<std::vector<uint8_t>> DpapiCredentialStore::ReadEncryptedBlob(std::wstring_view filename) const
	{
		try
		{
			const auto local = ApplicationData::Current().LocalFolder();
			const auto file = local.TryGetItemAsync(winrt::hstring(filename)).get();
			if (!file)
				return std::nullopt;

			const auto storageFile = file.as<StorageFile>();
			winrt::Windows::Storage::Streams::IBuffer buffer = FileIO::ReadBufferAsync(storageFile).get();
			winrt::com_array<uint8_t> result(buffer.Length());
			CryptographicBuffer::CopyToByteArray(buffer, result);
			return std::vector<uint8_t>(result.begin(), result.end());
		}
		catch (...)
		{
			return std::nullopt;
		}
	}

	void DpapiCredentialStore::WriteEncryptedBlob(std::wstring_view filename, std::vector<uint8_t> const& blob) const
	{
		try
		{
			const auto local = ApplicationData::Current().LocalFolder();
			const auto file = local.CreateFileAsync(winrt::hstring(filename), CreationCollisionOption::ReplaceExisting).get();
			winrt::Windows::Storage::Streams::IBuffer buffer = CryptographicBuffer::CreateFromByteArray(
				winrt::array_view<const uint8_t>(blob));
			FileIO::WriteBufferAsync(file, buffer).get();
		}
		catch (...)
		{
			// Non-fatal: persistence failure is handled by caller
		}
	}

	SteamCredentials DpapiCredentialStore::LoadSteamCredentials()
	{
		// Try DPAPI first
		if (auto blob = ReadEncryptedBlob(kSteamCredFile))
		{
			if (auto plaintext = Unprotect(*blob))
				return DeserializeSteamCredentials(*plaintext);
		}

		// Fallback: try PasswordVault migration
		if (MigrateFromPasswordVault())
		{
			if (auto blob = ReadEncryptedBlob(kSteamCredFile))
			{
				if (auto plaintext = Unprotect(*blob))
					return DeserializeSteamCredentials(*plaintext);
			}
		}

		return {};
	}

	void DpapiCredentialStore::SaveSteamCredentials(SteamCredentials const& credentials)
	{
		std::string plaintext = SerializeSteamCredentials(credentials);
		if (auto blob = Protect(plaintext))
			WriteEncryptedBlob(kSteamCredFile, *blob);
	}

	Credential DpapiCredentialStore::LoadEaCredential()
	{
		if (auto blob = ReadEncryptedBlob(kEaCredFile))
		{
			if (auto plaintext = Unprotect(*blob))
				return DeserializeEaCredential(*plaintext);
		}

		if (MigrateFromPasswordVault())
		{
			if (auto blob = ReadEncryptedBlob(kEaCredFile))
			{
				if (auto plaintext = Unprotect(*blob))
					return DeserializeEaCredential(*plaintext);
			}
		}

		return {};
	}

	void DpapiCredentialStore::SaveEaCredential(Credential const& credential)
	{
		std::string plaintext = SerializeEaCredential(credential);
		if (auto blob = Protect(plaintext))
			WriteEncryptedBlob(kEaCredFile, *blob);
	}

	std::string DpapiCredentialStore::LoadLogsBearerToken()
	{
		if (auto blob = ReadEncryptedBlob(kLogsBearerFile))
		{
			if (auto plaintext = Unprotect(*blob))
				return *plaintext;
		}

		if (MigrateFromPasswordVault())
		{
			if (auto blob = ReadEncryptedBlob(kLogsBearerFile))
			{
				if (auto plaintext = Unprotect(*blob))
					return *plaintext;
			}
		}

		return {};
	}

	void DpapiCredentialStore::SaveLogsBearerToken(std::string_view token)
	{
		if (token.empty())
		{
			try
			{
				const auto local = ApplicationData::Current().LocalFolder();
				const auto file = local.TryGetItemAsync(winrt::hstring(kLogsBearerFile)).get();
				if (file)
					file.as<StorageFile>().DeleteAsync().get();
			}
			catch (...)
			{
			}
			return;
		}

		if (auto blob = Protect(token))
			WriteEncryptedBlob(kLogsBearerFile, *blob);
	}

	void DpapiCredentialStore::ClearCredentials()
	{
		try
		{
			const auto local = ApplicationData::Current().LocalFolder();
			for (const auto filename : {kSteamCredFile, kEaCredFile, kLogsBearerFile})
			{
				const auto file = local.TryGetItemAsync(winrt::hstring(filename)).get();
				if (file)
					file.as<StorageFile>().DeleteAsync().get();
			}
		}
		catch (...)
		{
		}
	}

	bool DpapiCredentialStore::MigrateFromPasswordVault()
	{
		bool migrated = false;

		// Migrate EA credentials
		{
			Credential cred;
			cred.remid = ReadPasswordVaultSecret(kEaResource, L"remid");
			cred.sid = ReadPasswordVaultSecret(kEaResource, L"sid");
			cred.bearer_token = ReadPasswordVaultSecret(kEaResource, L"bearer");

			if (!cred.remid.empty() || !cred.sid.empty() || !cred.bearer_token.empty())
			{
				SaveEaCredential(cred);
				RemovePasswordVaultSecret(kEaResource, L"remid");
				RemovePasswordVaultSecret(kEaResource, L"sid");
				RemovePasswordVaultSecret(kEaResource, L"bearer");
				migrated = true;
			}
		}

		// Migrate Steam credentials
		{
			SteamCredentials cred;
			cred.authTicket = ReadPasswordVaultSecret(kSteamResource, L"ticket");
			cred.depotKey = ReadPasswordVaultSecret(kSteamResource, L"depot-key");
			cred.accountName = ReadPasswordVaultSecret(kSteamResource, L"account-name");

			if (!cred.authTicket.empty() || !cred.depotKey.empty() || !cred.accountName.empty())
			{
				SaveSteamCredentials(cred);
				RemovePasswordVaultSecret(kSteamResource, L"ticket");
				RemovePasswordVaultSecret(kSteamResource, L"depot-key");
				RemovePasswordVaultSecret(kSteamResource, L"account-name");
				migrated = true;
			}
		}

		// Migrate logs bearer token
		{
			std::string token = ReadPasswordVaultSecret(kLogsResource, L"bearer");
			if (!token.empty())
			{
				SaveLogsBearerToken(token);
				RemovePasswordVaultSecret(kLogsResource, L"bearer");
				migrated = true;
			}
		}

		return migrated;
	}

	std::string DpapiCredentialStore::LocalStatePath() const
	{
		return LocalFolderPath();
	}
} // namespace northstar::uwp
