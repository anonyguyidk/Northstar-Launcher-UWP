// LAN Token Portal — WinSock2 HTTP server for remote credential submission.
// Adapted from Java-UWP's web_relay_server.cpp / remote_file_server.cpp pattern.
// Only compiled for the UWP AppContainer target.

#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

#include "UwpLanTokenPortal.h"
#include "UwpCredentialStore.h"
#include "UwpStartupTrace.h"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Networking.Connectivity.h>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace northstar::uwp
{
	namespace
	{
		constexpr int kPortalPort = 8471;
		constexpr int kMaxClients = 4;

		std::string GeneratePin()
		{
			unsigned int value = 0;
			if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
				return {};
			value = 100000 + (value % 900000);
			char buf[16] = {};
			snprintf(buf, sizeof(buf), "%06u", value);
			return buf;
		}

		std::string GetLanIp()
		{
			using namespace winrt::Windows::Networking;
			using namespace winrt::Windows::Networking::Connectivity;

			std::string best;
			winrt::Windows::Foundation::Collections::IVectorView<HostName> hostNames = NetworkInformation::GetHostNames();
			for (uint32_t i = 0; i < hostNames.Size(); ++i)
			{
				HostName hn = hostNames.GetAt(i);
				auto ipInfo = hn.IPInformation();
				if (!ipInfo)
					continue;
				const auto type = ipInfo.NetworkAdapter().IanaInterfaceType();
				if (type != 6 && type != 71)
					continue;
				const auto ip = hn.CanonicalName();
				if (ip.empty())
					continue;
				std::wstring w(ip.c_str());
				std::string s(w.begin(), w.end());
				if (s.rfind("169.254.", 0) == 0)
					continue;
				if (s.rfind("127.", 0) == 0)
					continue;
				best = s;
				break;
			}
			if (best.empty())
				best = "127.0.0.1";
			return best;
		}

		std::string BuildUrl(const std::string& ip, int port)
		{
			return "http://" + ip + ":" + std::to_string(port);
		}
	} // namespace

	class LanTokenPortal
	{
	public:
		using SaveCallback = std::function<bool(const PortalSubmission&)>;

		LanTokenPortal() = default;
		~LanTokenPortal() { Stop(); }

		void Start(SaveCallback onSave)
		{
			std::lock_guard<std::mutex> lock(m_mtx);
			if (m_running)
				return;
			m_onSave = std::move(onSave);
			m_pin = GeneratePin();
			m_ip = GetLanIp();
			m_url = BuildUrl(m_ip, kPortalPort);
			m_running = true;
			m_thread = std::thread(&LanTokenPortal::Run, this);
		}

		void Stop()
		{
			std::lock_guard<std::mutex> lock(m_mtx);
			if (!m_running)
				return;
			m_running = false;
			if (m_listenSocket != INVALID_SOCKET)
			{
				closesocket(m_listenSocket);
				m_listenSocket = INVALID_SOCKET;
			}
			if (m_thread.joinable())
				m_thread.join();
			m_onSave = nullptr;
		}

		bool Running() const { return m_running; }
		std::string Url() const { return m_url; }
		std::string Pin() const { return m_pin; }

	private:
		void Run()
		{
			WSADATA wsaData;
			if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
				return;

			m_listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (m_listenSocket == INVALID_SOCKET)
			{
				WSACleanup();
				return;
			}

			int opt = 1;
			setsockopt(m_listenSocket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&opt), sizeof(opt));

			sockaddr_in addr {};
			addr.sin_family = AF_INET;
			addr.sin_port = htons(kPortalPort);
			addr.sin_addr.s_addr = INADDR_ANY;

			if (bind(m_listenSocket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
			{
				closesocket(m_listenSocket);
				m_listenSocket = INVALID_SOCKET;
				WSACleanup();
				return;
			}

			if (listen(m_listenSocket, kMaxClients) == SOCKET_ERROR)
			{
				closesocket(m_listenSocket);
				m_listenSocket = INVALID_SOCKET;
				WSACleanup();
				return;
			}

			while (true)
			{
				SOCKET client = INVALID_SOCKET;
				{
					std::lock_guard<std::mutex> lock(m_mtx);
					if (!m_running)
						break;
					client = accept(m_listenSocket, nullptr, nullptr);
				}
				if (client == INVALID_SOCKET)
					break;

				std::thread([this, client]() { HandleClient(client); }).detach();
			}

			WSACleanup();
		}

		void HandleClient(SOCKET client)
		{
			constexpr size_t kMaxRead = 64 * 1024;
			std::string buffer;
			buffer.reserve(kMaxRead);

			while (true)
			{
				char tmp[4096];
				int n = recv(client, tmp, sizeof(tmp), 0);
				if (n <= 0)
					break;
				buffer.append(tmp, n);
				if (buffer.size() >= 4 && buffer.substr(buffer.size() - 4) == "\r\n\r\n")
					break;
				if (buffer.size() > kMaxRead)
					break;
			}

			HttpRequest req;
			if (!ParseHttpRequest(buffer, req))
			{
				SendResponse(client, 400, "Bad Request", "text/plain", "Malformed request");
				closesocket(client);
				return;
			}

			if (req.method == "GET" && req.path == "/")
			{
				ServeForm(client);
			}
			else if (req.method == "POST" && req.path == "/submit")
			{
				HandleSubmit(client, req.body);
			}
			else
			{
				SendResponse(client, 404, "Not Found", "text/plain", "Not found");
			}

			closesocket(client);
		}

		void ServeForm(SOCKET client)
		{
			std::string html = R"(
<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>Northstar LAN Token Portal</title>
<style>
	body { font-family: system-ui, sans-serif; max-width: 480px; margin: 2rem auto; padding: 1rem; }
	.field { margin-bottom: 1rem; }
	label { display: block; margin-bottom: 0.25rem; font-weight: 600; }
	input[type=text], input[type=password] { width: 100%; padding: 0.5rem; box-sizing: border-box; }
	.btn { width: 100%; padding: 0.75rem; font-size: 1rem; background: #0066cc; color: white; border: none; border-radius: 4px; }
	.status { color: #666; font-size: 0.875rem; margin-top: 0.25rem; }
	.error { color: #cc0000; }
	.success { color: #006600; }
</style>
</head>
<body>
<h1>Northstar LAN Token Portal</h1>
<p>Enter your EA and Steam credentials to configure the launcher.</p>
<p class="status">PIN: <strong>)" +
							   HtmlEscape(m_pin) + R"(</strong></p>
<form method="POST" action="/submit">
	<div class="field">
		<label>PIN <span class="error">*</span></label>
		<input type="password" name="pin" required autocomplete="one-time-code" />
	</div>
	<fieldset>
		<legend>EA Account</legend>
		<div class="field">
			<label>remid <span class="error">*</span></label>
			<input type="text" name="ea_remid" required />
			<div class="status">Current: )" +
							   HtmlEscape(m_eaRemid.empty() ? "Not set" : "Configured") + R"(</div>
		</div>
		<div class="field">
			<label>sid <span class="error">*</span></label>
			<input type="text" name="ea_sid" required />
			<div class="status">Current: )" +
							   HtmlEscape(m_eaSid.empty() ? "Not set" : "Configured") + R"(</div>
		</div>
		<div class="field">
			<label>bearer token <span class="error">*</span></label>
			<input type="text" name="ea_bearer" required />
			<div class="status">Current: )" +
							   HtmlEscape(m_eaBearer.empty() ? "Not set" : "Configured") + R"(</div>
		</div>
	</fieldset>
	<fieldset>
		<legend>Steam</legend>
		<div class="field">
			<label>Auth Ticket <span class="error">*</span></label>
			<input type="text" name="steam_ticket" required />
			<div class="status">Current: )" +
							   HtmlEscape(m_steamTicket.empty() ? "Not set" : "Configured") + R"(</div>
		</div>
		<div class="field">
			<label>Depot Key (optional)</label>
			<input type="text" name="steam_depot_key" />
			<div class="status">Current: )" +
							   HtmlEscape(m_steamDepotKey.empty() ? "Not set" : "Configured") + R"(</div>
		</div>
	</fieldset>
	<button type="submit" class="btn">Submit & Save</button>
</form>
</body>
</html>
)";
			SendResponse(client, 200, "OK", "text/html; charset=utf-8", html);
		}

		void HandleSubmit(SOCKET client, const std::string& body)
		{
			std::lock_guard<std::mutex> lock(m_mtx);
			if (!m_onSave)
			{
				SendResponse(client, 503, "Service Unavailable", "text/plain", "Portal not ready");
				return;
			}

			sockaddr_in peer {};
			int peerLen = sizeof(peer);
			getpeername(client, reinterpret_cast<sockaddr*>(&peer), &peerLen);
			char peerIp[INET_ADDRSTRLEN];
			inet_ntop(AF_INET, &peer.sin_addr, peerIp, sizeof(peerIp));

			auto& tracker = m_lockouts[peerIp];
			uint64_t nowMs =
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
			if (tracker.IsLocked(nowMs))
			{
				SendResponse(client, 429, "Too Many Requests", "text/plain", "Too many failed attempts. Try again later.");
				return;
			}

			PortalSubmission submission;
			auto result = ValidateSubmission(body, m_pin, tracker.IsLocked(nowMs), submission);
			if (result != PortalSubmitResult::Ok)
			{
				tracker.NoteFailure(nowMs);
				std::string msg;
				switch (result)
				{
				case PortalSubmitResult::BadPin:
					msg = "Invalid PIN";
					break;
				case PortalSubmitResult::LockedOut:
					msg = "Too many failed attempts";
					break;
				case PortalSubmitResult::MissingEa:
					msg = "Missing or invalid EA fields";
					break;
				case PortalSubmitResult::MissingSteam:
					msg = "Missing or invalid Steam ticket";
					break;
				case PortalSubmitResult::FieldOversized:
					msg = "Field too large";
					break;
				case PortalSubmitResult::FieldUnsafe:
					msg = "Field contains invalid characters";
					break;
				case PortalSubmitResult::BodyOversized:
					msg = "Request body too large";
					break;
				default:
					msg = "Malformed request";
					break;
				}
				SendResponse(client, 400, "Bad Request", "text/plain", msg);
				return;
			}

			tracker.NoteSuccess();

			bool saved = m_onSave(submission);
			if (!saved)
			{
				SendResponse(client, 500, "Internal Server Error", "text/plain", "Failed to persist credentials");
				return;
			}

			m_eaRemid = submission.eaRemid;
			m_eaSid = submission.eaSid;
			m_eaBearer = submission.eaBearer;
			m_steamTicket = submission.steamTicket;
			m_steamDepotKey = submission.steamDepotKey;

			SendResponse(client, 200, "OK", "text/plain", "Credentials saved successfully. You may close this window.");
			Stop();
		}

		static void SendResponse(SOCKET s, int status, const char* statusText, const char* contentType, const std::string& body)
		{
			std::string response = "HTTP/1.1 " + std::to_string(status) + " " + statusText + "\r\n";
			response += "Content-Type: " + std::string(contentType) + "\r\n";
			response += "Content-Length: " + std::to_string(body.size()) + "\r\n";
			response += "Connection: close\r\n\r\n";
			response += body;
			const char* data = response.c_str();
			size_t len = response.size();
			size_t sent = 0;
			while (sent < len)
			{
				const int chunk = send(s, data + sent, static_cast<int>((std::min)(len - sent, static_cast<size_t>(64 * 1024))), 0);
				if (chunk <= 0)
					break;
				sent += chunk;
			}
		}

		mutable std::mutex m_mtx;
		bool m_running = false;
		std::string m_pin;
		std::string m_ip;
		std::string m_url;
		std::string m_eaRemid;
		std::string m_eaSid;
		std::string m_eaBearer;
		std::string m_steamTicket;
		std::string m_steamDepotKey;
		SOCKET m_listenSocket = INVALID_SOCKET;
		std::thread m_thread;
		std::map<std::string, PinLockoutTracker> m_lockouts;
		SaveCallback m_onSave;
	};

} // namespace northstar::uwp

// ---------------------------------------------------------------------
// C-style API for UwpApp.cpp (avoids exposing the class in the header)
// ---------------------------------------------------------------------
namespace northstar::uwp
{
	static LanTokenPortal g_portal;

	void StartLanTokenPortal(LanTokenPortal::SaveCallback onSave)
	{
		g_portal.Start(std::move(onSave));
	}
	void StopLanTokenPortal()
	{
		g_portal.Stop();
	}
	bool LanTokenPortalRunning()
	{
		return g_portal.Running();
	}
	std::string LanTokenPortalUrl()
	{
		return g_portal.Url();
	}
	std::string LanTokenPortalPin()
	{
		return g_portal.Pin();
	}
} // namespace northstar::uwp

#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER
