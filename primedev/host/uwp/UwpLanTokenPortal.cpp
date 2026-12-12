// LAN Token Portal — WinSock2 HTTP server for remote credential submission.
// Adapted from Java-UWP's web_relay_server.cpp / remote_file_server.cpp pattern.
// Only compiled for the UWP AppContainer target.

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

		// Discovers the first usable LAN IPv4 address via NetworkInformation,
		// matching the Java-UWP remote_file_server.cpp approach.
		std::string DiscoverLanAddress()
		{
			try
			{
				using namespace winrt::Windows::Networking;
				using namespace winrt::Windows::Networking::Connectivity;
				const auto profiles = NetworkInformation::GetConnectionProfiles();
				for (const auto& host : NetworkInformation::GetHostNames())
				{
					if (host.Type() != HostNameType::Ipv4 || !host.IPInformation())
						continue;
					const auto adapter = host.IPInformation().NetworkAdapter();
					if (!adapter)
						continue;
					const std::string address = winrt::to_string(host.CanonicalName());
					if (address == "0.0.0.0" || address.rfind("127.", 0) == 0 || address.rfind("169.254.", 0) == 0)
						continue;
					for (const auto& profile : profiles)
					{
						const auto connected = profile.NetworkAdapter();
						if (connected && connected.NetworkAdapterId() == adapter.NetworkAdapterId() &&
							profile.GetNetworkConnectivityLevel() != NetworkConnectivityLevel::None)
							return address;
					}
				}
			}
			catch (...)
			{
				WriteStartupTrace("Portal: LAN address discovery failed");
			}
			return {};
		}

		bool SendAll(SOCKET s, const char* data, size_t len)
		{
			size_t sent = 0;
			while (sent < len)
			{
				const int chunk = send(s, data + sent, static_cast<int>((std::min)(len - sent, static_cast<size_t>(64 * 1024))), 0);
				if (chunk <= 0)
					return false;
				sent += static_cast<size_t>(chunk);
			}
			return true;
		}

		bool SendResponse(SOCKET s, int status, const char* statusText, const char* contentType, const std::string& body)
		{
			std::ostringstream head;
			head << "HTTP/1.1 " << status << " " << statusText << "\r\n"
				 << "Content-Type: " << contentType << "\r\n"
				 << "Content-Length: " << body.size() << "\r\n"
				 << "Cache-Control: no-store\r\n"
				 << "X-Content-Type-Options: nosniff\r\n"
				 << "Connection: close\r\n\r\n";
			const std::string h = head.str();
			if (!SendAll(s, h.data(), h.size()))
				return false;
			if (!body.empty() && !SendAll(s, body.data(), body.size()))
				return false;
			return true;
		}

		// Mobile-friendly single-page form. No secrets echoed; status labels only.
		std::string BuildFormPage(const std::string& statusMessage, bool eaConfigured, bool steamConfigured, const std::string& error)
		{
			std::ostringstream page;
			page << R"PAGE(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<title>Northstar Token Portal</title>
<style>
:root{--bg:#0a0e1a;--card:#111827;--line:#1f2937;--text:#e5e7eb;--muted:#9ca3af;--accent:#34d399;--blue:#60a5fa;--red:#f87171;}
*{box-sizing:border-box;margin:0;padding:0;}
body{font:16px/1.5 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;background:var(--bg);color:var(--text);padding:16px;max-width:480px;margin:0 auto;}
h1{font-size:22px;margin-bottom:4px;}
.sub{color:var(--muted);font-size:14px;margin-bottom:20px;}
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:20px;margin-bottom:16px;}
.status{display:flex;gap:12px;margin-bottom:16px;}
.badge{padding:4px 12px;border-radius:6px;font-size:13px;font-weight:600;}
.badge.on{background:#064e3b;color:var(--accent);}
.badge.off{background:#1f2937;color:var(--muted);}
label{display:block;font-size:14px;color:var(--muted);margin-bottom:4px;margin-top:12px;}
input[type=text],input[type=password]{width:100%;padding:10px 12px;border:1px solid var(--line);border-radius:8px;background:var(--bg);color:var(--text);font:inherit;font-size:15px;}
input:focus{outline:none;border-color:var(--blue);}
.pin-input{font-size:24px!important;text-align:center;letter-spacing:8px;font-weight:700;}
button{width:100%;padding:14px;margin-top:20px;border:none;border-radius:10px;background:var(--accent);color:#000;font:inherit;font-size:17px;font-weight:700;cursor:pointer;}
button:active{opacity:0.85;}
.msg{padding:12px;border-radius:8px;margin-top:16px;font-size:14px;text-align:center;}
.msg.ok{background:#064e3b;color:var(--accent);}
.msg.err{background:#7f1d1d;color:var(--red);}
.hint{color:var(--muted);font-size:12px;margin-top:8px;text-align:center;}
</style>
</head>
<body>
<h1>Northstar Token Portal</h1>
<p class="sub">Submit EA + Steam credentials from this device.</p>
<div class="status">
)PAGE";
			page << "<span class=\"badge " << (eaConfigured ? "on" : "off") << "\">EA: " << (eaConfigured ? "Configured" : "Not set")
				 << "</span>";
			page << "<span class=\"badge " << (steamConfigured ? "on" : "off")
				 << "\">Steam: " << (steamConfigured ? "Configured" : "Not set") << "</span>";
			page << R"PAGE(</div>
<div class="card">
<form method="post" action="/submit">
<label for="pin">Session PIN (shown on Xbox screen)</label>
<input type="text" id="pin" name="pin" class="pin-input" inputmode="numeric" pattern="[0-9]{6}" maxlength="6" autocomplete="one-time-code" required autofocus>
<label for="ea_remid">EA Remid</label>
<input type="password" id="ea_remid" name="ea_remid" autocomplete="off" required>
<label for="ea_sid">EA SID</label>
<input type="password" id="ea_sid" name="ea_sid" autocomplete="off" required>
<label for="ea_bearer">EA Bearer Token (QV0...)</label>
<input type="password" id="ea_bearer" name="ea_bearer" autocomplete="off" required>
<label for="steam_ticket">Steam Auth Ticket</label>
<input type="password" id="steam_ticket" name="steam_ticket" autocomplete="off" required>
<label for="steam_depot_key">Steam Depot Key (optional)</label>
<input type="password" id="steam_depot_key" name="steam_depot_key" autocomplete="off">
<button type="submit">Save Credentials</button>
</form>
)PAGE";
			if (!statusMessage.empty())
				page << "<div class=\"msg ok\">" << HtmlEscape(statusMessage) << "</div>";
			if (!error.empty())
				page << "<div class=\"msg err\">" << HtmlEscape(error) << "</div>";
			page << R"PAGE(</div>
<p class="hint">Values are stored in the Windows PasswordVault on the Xbox.<br>
This portal stops after a successful save or when toggled off.</p>
</body>
</html>
)PAGE";
			return page.str();
		}

	} // namespace

	class LanTokenPortal
	{
	public:
		using SaveCallback = std::function<bool(const PortalSubmission&)>;

		void Start(SaveCallback onSave)
		{
			if (m_running.load() || m_starting.exchange(true))
				return;
			if (m_thread.joinable())
				m_thread.join();

			m_pin = GeneratePin();
			if (m_pin.empty())
			{
				WriteStartupTrace("Portal: secure PIN generation failed");
				m_starting.store(false);
				return;
			}
			m_address = DiscoverLanAddress();
			if (m_address.empty())
			{
				WriteStartupTrace("Portal: no LAN address available");
				m_starting.store(false);
				m_pin.clear();
				return;
			}
			m_onSave = std::move(onSave);
			m_eaConfigured = false;
			m_steamConfigured = false;
			m_lastStatus.clear();
			m_lockouts.clear();
			m_stop.store(false);
			m_thread = std::thread([this]() { ThreadMain(); });
		}

		void Stop()
		{
			m_stop.store(true);
			if (!m_running.load())
			{
				if (m_thread.joinable())
					m_thread.join();
				m_pin.clear();
				m_address.clear();
				m_starting.store(false);
				return;
			}
			SOCKET ls = m_listenSocket.exchange(INVALID_SOCKET);
			if (ls != INVALID_SOCKET)
			{
				shutdown(ls, SD_BOTH);
				closesocket(ls);
			}
			WakeListener();
			if (m_thread.joinable())
				m_thread.join();
			m_running.store(false);
			m_starting.store(false);
			m_pin.clear();
			m_address.clear();
		}

		bool Running() const { return m_running.load(); }
		std::string Pin() const { return m_pin; }
		std::string Address() const { return m_address; }
		int Port() const { return kPortalPort; }
		std::string Url() const { return m_address.empty() ? std::string {} : "http://" + m_address + ":" + std::to_string(kPortalPort); }

	private:
		std::atomic<bool> m_running {false};
		std::atomic<bool> m_starting {false};
		std::atomic<bool> m_stop {false};
		std::atomic<SOCKET> m_listenSocket {INVALID_SOCKET};
		std::thread m_thread;
		std::string m_pin;
		std::string m_address;
		SaveCallback m_onSave;
		bool m_eaConfigured = false;
		bool m_steamConfigured = false;
		std::string m_lastStatus;

		// Only touched from the accept-loop thread (single client at a time).
		std::map<unsigned long, PinLockoutTracker> m_lockouts;

		void WakeListener()
		{
			SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (s == INVALID_SOCKET)
				return;
			sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
			addr.sin_port = htons(kPortalPort);
			connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
			closesocket(s);
		}

		uint64_t NowMs() const
		{
			return static_cast<uint64_t>(
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
		}

		void ThreadMain()
		{
			WSADATA wsa = {};
			if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
			{
				WriteStartupTrace("Portal: WSAStartup failed");
				m_starting.store(false);
				return;
			}
			SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (s == INVALID_SOCKET)
			{
				WriteStartupTrace("Portal: socket creation failed");
				WSACleanup();
				m_starting.store(false);
				return;
			}
			BOOL reuse = TRUE;
			setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
			sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_addr.s_addr = htonl(INADDR_ANY);
			addr.sin_port = htons(kPortalPort);
			if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(s, 4) != 0)
			{
				WriteStartupTrace("Portal: bind/listen failed on port " + std::to_string(kPortalPort));
				closesocket(s);
				WSACleanup();
				m_starting.store(false);
				return;
			}
			m_listenSocket.store(s);
			m_running.store(true);
			m_starting.store(false);
			WriteStartupTrace("Portal: listening on " + Url());

			while (!m_stop.load())
			{
				fd_set readSet;
				FD_ZERO(&readSet);
				FD_SET(s, &readSet);
				timeval tv = {};
				tv.tv_sec = 0;
				tv.tv_usec = 250000;
				if (select(0, &readSet, nullptr, nullptr, &tv) <= 0)
					continue;
				sockaddr_in peerAddr = {};
				int peerLen = static_cast<int>(sizeof(peerAddr));
				SOCKET client = accept(s, reinterpret_cast<sockaddr*>(&peerAddr), &peerLen);
				if (client == INVALID_SOCKET)
					continue;
				if (m_stop.load())
				{
					closesocket(client);
					break;
				}
				const DWORD rcvTimeout = 5000;
				const DWORD sndTimeout = 5000;
				setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeout), sizeof(rcvTimeout));
				setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sndTimeout), sizeof(sndTimeout));
				HandleClient(client, peerAddr.sin_addr.s_addr);
				closesocket(client);
			}

			SOCKET old = m_listenSocket.exchange(INVALID_SOCKET);
			if (old != INVALID_SOCKET)
				closesocket(old);
			WSACleanup();
			m_running.store(false);
			WriteStartupTrace("Portal: stopped");
		}

		void HandleClient(SOCKET client, unsigned long peer)
		{
			const uint64_t now = NowMs();
			auto lockIt = m_lockouts.find(peer);
			const bool locked = lockIt != m_lockouts.end() && lockIt->second.IsLocked(now);

			// Read the full request (headers + body)
			std::string raw;
			char buffer[4096];
			std::size_t headerEnd = std::string::npos;
			while (raw.size() < kMaxPortalBodyBytes + 4096)
			{
				const int read = recv(client, buffer, sizeof(buffer), 0);
				if (read <= 0)
					return;
				raw.append(buffer, static_cast<std::size_t>(read));
				headerEnd = raw.find("\r\n\r\n");
				if (headerEnd != std::string::npos)
				{
					// Check if we have the full body
					std::string lower(raw.substr(0, headerEnd));
					std::transform(
						lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					std::size_t contentLength = 0;
					const std::size_t cl = lower.find("content-length:");
					if (cl != std::string::npos)
						contentLength = static_cast<std::size_t>(std::strtoul(raw.c_str() + cl + 15, nullptr, 10));
					if (raw.size() >= headerEnd + 4 + contentLength)
						break;
				}
			}

			HttpRequest request;
			if (!ParseHttpRequest(raw, request))
			{
				SendResponse(client, 400, "Bad Request", "text/plain", "Bad request");
				return;
			}

			if (request.method == "GET" && (request.path == "/" || request.path == "/index.html"))
			{
				SendResponse(
					client, 200, "OK", "text/html; charset=utf-8", BuildFormPage(m_lastStatus, m_eaConfigured, m_steamConfigured, {}));
				return;
			}

			if (request.method == "POST" && request.path == "/submit")
			{
				PortalSubmission submission;
				const auto result = ValidateSubmission(request.body, m_pin, locked, submission);
				switch (result)
				{
				case PortalSubmitResult::LockedOut:
					SendResponse(
						client,
						429,
						"Too Many Requests",
						"text/html; charset=utf-8",
						BuildFormPage({}, m_eaConfigured, m_steamConfigured, "Too many PIN attempts. Wait and try again."));
					return;
				case PortalSubmitResult::BadPin:
					m_lockouts[peer].NoteFailure(now);
					SendResponse(
						client,
						401,
						"Unauthorized",
						"text/html; charset=utf-8",
						BuildFormPage({}, m_eaConfigured, m_steamConfigured, "Wrong PIN. Check the Xbox screen."));
					return;
				case PortalSubmitResult::BodyOversized:
					SendResponse(client, 413, "Payload Too Large", "text/plain", "Body too large");
					return;
				case PortalSubmitResult::MissingEa:
				case PortalSubmitResult::MissingSteam:
				case PortalSubmitResult::FieldUnsafe:
				case PortalSubmitResult::FieldOversized:
					SendResponse(
						client,
						422,
						"Unprocessable Entity",
						"text/html; charset=utf-8",
						BuildFormPage(
							{},
							m_eaConfigured,
							m_steamConfigured,
							"Invalid or missing fields. All EA fields and Steam ticket are required."));
					return;
				case PortalSubmitResult::Malformed:
					SendResponse(client, 400, "Bad Request", "text/plain", "Malformed submission");
					return;
				case PortalSubmitResult::Ok:
					break;
				}

				// PIN validated — clear lockout
				m_lockouts.erase(peer);

				// Persist via callback (runs on this thread; the callback must be thread-safe)
				if (m_onSave && m_onSave(submission))
				{
					m_eaConfigured = true;
					m_steamConfigured = true;
					m_lastStatus = "Credentials saved successfully!";
					SendResponse(
						client, 200, "OK", "text/html; charset=utf-8", BuildFormPage(m_lastStatus, m_eaConfigured, m_steamConfigured, {}));
					WriteStartupTrace("Portal: credentials saved via LAN submission [redacted]");
				}
				else
				{
					SendResponse(
						client,
						500,
						"Internal Server Error",
						"text/html; charset=utf-8",
						BuildFormPage({}, m_eaConfigured, m_steamConfigured, "Save failed. Please try again."));
				}
				return;
			}

			SendResponse(client, 404, "Not Found", "text/plain", "Not found");
		}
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
