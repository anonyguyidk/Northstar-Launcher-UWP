#include "UwpCredentialStore.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.AccessCache.h>
#include <winrt/Windows.Storage.Streams.h>

#include <string_view>

namespace northstar::uwp
{
	namespace
	{
		using winrt::Windows::Security::Credentials::PasswordCredential;
		using winrt::Windows::Security::Credentials::PasswordVault;
		constexpr std::wstring_view kEaResource = L"NorthstarLauncher.EA";
		constexpr std::wstring_view kSteamResource = L"NorthstarLauncher.Steam.Depot1237970";
		constexpr std::wstring_view kLogsResource = L"NorthstarLauncher.Diagnostics.Logs";
		constexpr std::wstring_view kLogWebhookSettingsFile = L"northstar-log-webhook.settings";

		std::string ReadSecret(std::wstring_view resource, std::wstring_view name)
		{
			try
			{
				PasswordVault vault;
				const auto credential = vault.Retrieve(winrt::hstring(resource), winrt::hstring(name));
				return winrt::to_string(credential.Password());
			}
			catch (...)
			{
				return {};
			}
		}

		void WriteSecret(std::wstring_view resource, std::wstring_view name, std::string_view value)
		{
			PasswordVault vault;
			try
			{
				vault.Remove(vault.Retrieve(winrt::hstring(resource), winrt::hstring(name)));
			}
			catch (...)
			{
			}
			if (!value.empty())
				vault.Add(PasswordCredential(winrt::hstring(resource), winrt::hstring(name), winrt::to_hstring(value)));
		}

		std::string LocalFolderPath()
		{
			return winrt::to_string(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path());
		}
	} // namespace

	Credential CredentialStore::LoadEaCredential()
	{
		Credential credential;
		credential.remid = ReadSecret(kEaResource, L"remid");
		credential.sid = ReadSecret(kEaResource, L"sid");
		credential.bearer_token = ReadSecret(kEaResource, L"bearer");
		return credential;
	}

	SteamCredentials CredentialStore::LoadSteamCredentials()
	{
		return {ReadSecret(kSteamResource, L"ticket"), ReadSecret(kSteamResource, L"depot-key"), ReadSecret(kSteamResource, L"account-name")};
	}

	void CredentialStore::SaveEaCredential(Credential const& credential)
	{
		WriteSecret(kEaResource, L"remid", credential.remid);
		WriteSecret(kEaResource, L"sid", credential.sid);
		WriteSecret(kEaResource, L"bearer", credential.bearer_token);
	}

	void CredentialStore::SaveSteamCredentials(SteamCredentials const& credentials)
	{
		WriteSecret(kSteamResource, L"ticket", credentials.authTicket);
		WriteSecret(kSteamResource, L"depot-key", credentials.depotKey);
		WriteSecret(kSteamResource, L"account-name", credentials.accountName);
	}

	std::optional<StorageSelection> CredentialStore::LoadStorageSelection()
	{
		try
		{
			const auto local = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
			const auto file = local.GetFileAsync(L"northstar-storage.selection").get();
			auto selection = ParseStorageSelection(winrt::to_string(winrt::Windows::Storage::FileIO::ReadTextAsync(file).get()));
			if (!selection)
				return std::nullopt;
			if (!selection->accessToken.empty())
			{
				// Rehydrate the brokered grant on every launch; do not assume the
				// persisted path alone retains AppContainer access.
				const auto folder = winrt::Windows::Storage::AccessCache::StorageApplicationPermissions::FutureAccessList()
										.GetFolderAsync(winrt::to_hstring(selection->accessToken))
										.get();
				selection->path = winrt::to_string(folder.Path());
			}
			return selection;
		}
		catch (...)
		{
			return std::nullopt;
		}
	}

	void CredentialStore::SaveStorageSelection(StorageSelection const& selection)
	{
		const auto local = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
		const auto file =
			local.CreateFileAsync(L"northstar-storage.selection", winrt::Windows::Storage::CreationCollisionOption::ReplaceExisting).get();
		winrt::Windows::Storage::FileIO::WriteTextAsync(file, winrt::to_hstring(SerializeStorageSelection(selection))).get();
	}

	std::optional<DiagnosticsSelection> CredentialStore::LoadDiagnosticsSelection()
	{
		try
		{
			const auto local = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
			const auto file = local.GetFileAsync(L"northstar-diagnostics.selection").get();
			auto selection = ParseDiagnosticsSelection(winrt::to_string(winrt::Windows::Storage::FileIO::ReadTextAsync(file).get()));
			if (selection && selection->kind == DiagnosticsDestinationKind::External && !selection->accessToken.empty())
			{
				const auto folder = winrt::Windows::Storage::AccessCache::StorageApplicationPermissions::FutureAccessList()
										.GetFolderAsync(winrt::to_hstring(selection->accessToken))
										.get();
				selection->path = winrt::to_string(folder.Path());
			}
			return selection;
		}
		catch (...)
		{
			return std::nullopt;
		}
	}

	void CredentialStore::SaveDiagnosticsSelection(DiagnosticsSelection const& selection)
	{
		const auto local = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
		const auto file =
			local.CreateFileAsync(L"northstar-diagnostics.selection", winrt::Windows::Storage::CreationCollisionOption::ReplaceExisting)
				.get();
		winrt::Windows::Storage::FileIO::WriteTextAsync(file, winrt::to_hstring(SerializeDiagnosticsSelection(selection))).get();
	}

	LogUploadSettings CredentialStore::LoadLogUploadSettings()
	{
		LogUploadSettings settings;
		try
		{
			const auto local = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
			const auto item = local.TryGetItemAsync(winrt::hstring(kLogWebhookSettingsFile)).get();
			if (item)
			{
				const auto file = item.as<winrt::Windows::Storage::StorageFile>();
				settings = ParseLogWebhookSettings(winrt::to_string(winrt::Windows::Storage::FileIO::ReadTextAsync(file).get()));
			}
			else
			{
				const auto file = local.CreateFileAsync(winrt::hstring(kLogWebhookSettingsFile)).get();
				winrt::Windows::Storage::FileIO::WriteTextAsync(file, winrt::to_hstring(SerializeLogWebhookSettings(LogUploadSettings {})))
					.get();
			}
		}
		catch (...)
		{
			// Missing or malformed non-secret configuration is non-fatal. In
			// particular, an existing malformed file is never overwritten.
		}
		settings.bearerToken = ReadSecret(kLogsResource, L"bearer");
		return settings;
	}

	void CredentialStore::SaveLogUploadSettings(LogUploadSettings const& settings)
	{
		const auto local = winrt::Windows::Storage::ApplicationData::Current().LocalFolder();
		const auto file =
			local
				.CreateFileAsync(winrt::hstring(kLogWebhookSettingsFile), winrt::Windows::Storage::CreationCollisionOption::ReplaceExisting)
				.get();
		winrt::Windows::Storage::FileIO::WriteTextAsync(file, winrt::to_hstring(SerializeLogWebhookSettings(settings))).get();
	}

	void CredentialStore::SaveLogsBearerToken(std::string_view token)
	{
		WriteSecret(kLogsResource, L"bearer", token);
	}

	std::string CredentialStore::LocalStatePath() const
	{
		return LocalFolderPath();
	}
} // namespace northstar::uwp
