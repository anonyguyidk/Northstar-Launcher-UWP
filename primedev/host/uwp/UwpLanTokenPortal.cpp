// LAN Token Portal — Windows.Networking.Sockets HTTP server for remote credential submission.
// Adapted from Java-UWP's web_relay_server.cpp / remote_file_server.cpp pattern.
// Only compiled for the UWP AppContainer target.

#include "config/profile.h"

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

// winsock2.h must be included before windows.h; define WIN32_LEAN_AND_MEAN
// first so windows.h never pulls in the legacy winsock.h.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <bcrypt.h>

#include "UwpLanTokenPortal.h"
#include "UwpCredentialStore.h"
#include "core/steam_cm_client.h"
#include "UwpStartupTrace.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace northstar::uwp
{
	namespace
	{
		constexpr int kMaxClients = 4;
		constexpr uint32_t kReceiveChunkBytes = 16U * 1024U;
		constexpr auto kBindWaitTimeout = std::chrono::seconds(10);

		std::string GeneratePin()
		{
			unsigned int value = 0;
			if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
				return {};
			value = 100000 + (value % 900000);
			char buf[16] = {};
			std::snprintf(buf, sizeof(buf), "%06u", value);
			return buf;
		}

		// LAN IPv4 discovery via Win32 GetAdaptersAddresses.
		// NetworkInformation (C++/WinRT) is NOT supported on Xbox per Microsoft
		// (UWP features not supported on Xbox), so use the Win32 API instead.
		// Matches the jadyx network_portal.cpp pattern: Ethernet/Wi-Fi adapters
		// that are up, gateway-equipped adapters first, RFC1918/link-local only.
		std::string GetLanIp()
		{
			std::vector<uint8_t> data(16 * 1024);
			ULONG size = static_cast<ULONG>(data.size());
			ULONG result = 0;
			for (int attempt = 0; attempt < 4; ++attempt)
			{
				result = GetAdaptersAddresses(
					AF_INET,
					GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS,
					nullptr,
					reinterpret_cast<IP_ADAPTER_ADDRESSES*>(data.data()),
					&size);
				if (result != ERROR_BUFFER_OVERFLOW)
					break;
				if (size > 1024 * 1024)
					return "127.0.0.1";
				data.resize(size);
			}
			if (result != NO_ERROR)
				return "127.0.0.1";

			std::string bestWithGateway;
			std::string bestAny;
			for (auto* a = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(data.data()); a; a = a->Next)
			{
				if (a->OperStatus != IfOperStatusUp)
					continue;
				if (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211)
					continue;
				for (auto* u = a->FirstUnicastAddress; u; u = u->Next)
				{
					if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET)
						continue;
					if (u->DadState != IpDadStatePreferred && u->DadState != IpDadStateDeprecated)
						continue;
					const auto* ip = &reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr)->sin_addr;
					const uint32_t v = ntohl(ip->s_addr);
					// Skip loopback; keep RFC1918 + link-local only.
					if ((v >> 24) == 127)
						continue;
					const bool rfc1918 = (v >> 24) == 10 || (v >> 20) == 0xac1 || (v >> 16) == 0xc0a8;
					const bool linkLocal = (v >> 16) == 0xa9fe;
					if (!rfc1918 && !linkLocal)
						continue;
					char address[INET_ADDRSTRLEN] = {};
					if (!InetNtopA(AF_INET, const_cast<in_addr*>(ip), address, sizeof(address)))
						continue;
					if (bestAny.empty())
						bestAny = address;
					if (a->FirstGatewayAddress != nullptr && bestWithGateway.empty())
						bestWithGateway = address;
				}
			}
			if (!bestWithGateway.empty())
				return bestWithGateway;
			if (!bestAny.empty())
				return bestAny;
			return "127.0.0.1";
		}
	} // namespace

	namespace
	{
		using StreamSocketListener = winrt::Windows::Networking::Sockets::StreamSocketListener;
		using StreamSocket = winrt::Windows::Networking::Sockets::StreamSocket;
		using StreamSocketListenerConnectionReceivedEventArgs =
			winrt::Windows::Networking::Sockets::StreamSocketListenerConnectionReceivedEventArgs;
		using DataReader = winrt::Windows::Storage::Streams::DataReader;
		using DataWriter = winrt::Windows::Storage::Streams::DataWriter;

		// A request worker. The completion flag is a separate allocation so
		// the worker thread never captures its own PortalWorker; that would
		// create a reference cycle that keeps the thread handle alive.
		struct PortalWorker
		{
			std::thread thread;
			std::shared_ptr<std::atomic<bool>> done {std::make_shared<std::atomic<bool>>(false)};

			~PortalWorker()
			{
				// Only reached if the portal was torn down without joining the
				// worker. The worker keeps the shared state alive, so it can
				// never touch freed memory.
				if (thread.joinable())
					thread.detach();
			}
		};

		// Signals that a WinRT async operation reached a final state. The
		// Completed handler is the only reliable completion signal for a WinRT
		// async operation, and the signal is shared so a late completion after
		// a timeout cannot touch a dead object.
		struct AsyncSignal
		{
			std::mutex mtx;
			std::condition_variable cv;
			bool done = false;

			void Signal()
			{
				{
					std::lock_guard<std::mutex> lock(mtx);
					done = true;
				}
				cv.notify_all();
			}

			bool WaitFor(std::chrono::steady_clock::duration timeout)
			{
				std::unique_lock<std::mutex> lock(mtx);
				return cv.wait_for(lock, timeout, [this]() { return done; });
			}
		};

		// All mutable portal state lives in a shared object. WinRT callbacks and
		// worker threads hold a shared_ptr to it, so the portal can be destroyed
		// without leaving a callback pointing at a destroyed object; the
		// "destroyed" flag turns those late callbacks into no-ops.
		struct PortalState
		{
			mutable std::mutex mtx;
			std::condition_variable cv;
			std::atomic<bool> destroyed {false};
			std::atomic<uint64_t> generation {0};
			std::atomic<int> clients {0};

			bool running = false;
			bool starting = false;
			std::string pin;
			std::string ip;
			std::string url;
			std::string eaRemid;
			std::string eaSid;
			std::string eaBearer;
			std::string steamTicket;
			std::string steamUsername;
			std::string steamDepotKey;
			std::string logsBearerToken;
			bool hasLogsBearerToken = false;
			std::string webhookUrl;
			// QR sign-in state
			std::string qrChallengeUrl;
			std::string qrStatus;           // "idle" | "waiting" | "scanned" | "approved" | "error"
			std::string qrError;
			NS::Steam::SteamCmClient::QrSession qrSession;
			bool qrActive = false;
			StreamSocketListener listener = nullptr;
			std::shared_ptr<AsyncSignal> bindSignal;
			std::vector<std::shared_ptr<PortalWorker>> workers;
			std::map<std::string, StreamSocket> openSockets;
			std::map<std::string, PinLockoutTracker> lockouts;
			LanTokenPortalSaveCallback onSave;

			bool IsCurrent(uint64_t currentGeneration) const
			{
				return !destroyed.load(std::memory_order_acquire) && generation.load(std::memory_order_acquire) == currentGeneration;
			}
		};

		// The peer address identifies a client for the per-peer PIN lockout.
		// StreamSocket exposes the addresses through Information(); the
		// canonical name is the IPv4/IPv6 text form for a TCP peer.
		std::string PeerKey(StreamSocket socket)
		{
			try
			{
				const auto information = socket.Information();
				if (information)
				{
					const auto address = information.RemoteAddress();
					if (address)
						return winrt::to_string(address.CanonicalName());
				}
			}
			catch (...)
			{
			}
			return "unknown";
		}

		void CloseListener(StreamSocketListener listener)
		{
			if (!listener)
				return;
			try
			{
				listener.Close();
			}
			catch (...)
			{
			}
		}

		void SendResponse(StreamSocket socket, int status, const char* statusText, const char* contentType, const std::string& body)
		{
			std::string response = "HTTP/1.1 " + std::to_string(status) + " " + statusText + "\r\n";
			response += "Content-Type: " + std::string(contentType) + "\r\n";
			response += "Content-Length: " + std::to_string(body.size()) + "\r\n";
			response += "Cache-Control: no-store\r\n";
			response += "X-Content-Type-Options: nosniff\r\n";
			response += "Connection: close\r\n\r\n";
			response += body;

			// WinRT sockets take a byte buffer; write it in bounded chunks so a
			// large response never needs one oversized allocation.
			std::size_t offset = 0;
			while (offset < response.size())
			{
				const std::size_t remaining = response.size() - offset;
				const uint32_t chunk = static_cast<uint32_t>((std::min)(remaining, static_cast<std::size_t>(64 * 1024)));
				DataWriter writer;
				writer.WriteBytes(winrt::array_view<const uint8_t>(reinterpret_cast<const uint8_t*>(response.data() + offset), chunk));
				socket.OutputStream().WriteAsync(writer.DetachBuffer()).get();
				offset += chunk;
			}
			try
			{
				socket.OutputStream().FlushAsync().get();
			}
			catch (...)
			{
			}
		}

		// Stops accepting new connections without joining worker threads and
		// without closing the socket that is currently answering a request.
		void RequestStopListening(const std::shared_ptr<PortalState>& state)
		{
			StreamSocketListener listener = nullptr;
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				state->running = false;
				// No further submission can be persisted after the portal has
				// stopped listening.
				state->onSave = nullptr;
				listener = std::exchange(state->listener, nullptr);
			}
			CloseListener(listener);
		}

		void ServeForm(const std::shared_ptr<PortalState>& state, uint64_t generation, StreamSocket socket)
		{
			std::string eaRemid;
			std::string eaSid;
			std::string eaBearer;
			std::string steamTicket;
			std::string steamUsername;
			std::string steamDepotKey;
			std::string logsBearerToken;
			std::string webhookUrl;
			std::string qrChallengeUrl;
			std::string qrStatus;
			std::string qrError;
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation))
					return;
				eaRemid = state->eaRemid;
				eaSid = state->eaSid;
				eaBearer = state->eaBearer;
				steamTicket = state->steamTicket;
				steamUsername = state->steamUsername;
				steamDepotKey = state->steamDepotKey;
				logsBearerToken = state->logsBearerToken;
				webhookUrl = state->webhookUrl;
				qrChallengeUrl = state->qrChallengeUrl;
				qrStatus = state->qrStatus;
				qrError = state->qrError;
			}
			SendResponse(
				socket,
				200,
				"OK",
				"text/html; charset=utf-8",
				BuildFormHtml(eaRemid, eaSid, eaBearer, steamTicket, steamUsername, steamDepotKey, logsBearerToken, webhookUrl, qrChallengeUrl, qrStatus, qrError));
		}

		void HandleSubmit(
			const std::shared_ptr<PortalState>& state,
			uint64_t generation,
			StreamSocket socket,
			const std::string& body,
			const std::string& query)
		{
			// The submit path never holds the state mutex while the persistence
			// callback runs, so a callback that stops the portal cannot deadlock
			// against the mutex it would otherwise need.
			std::string pin;
			std::string currentWebhookUrl;
			LanTokenPortalSaveCallback onSave;
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation))
					return;
				pin = state->pin;
				currentWebhookUrl = state->webhookUrl;
				onSave = state->onSave;
			}
			if (!onSave)
			{
				SendResponse(socket, 503, "Service Unavailable", "text/plain; charset=utf-8", "Portal not ready");
				return;
			}

			const std::string peer = PeerKey(socket);
			const uint64_t nowMs =
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();

			PinLockoutTracker tracker;
			bool peerLocked = false;
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				auto& entry = state->lockouts[peer];
				peerLocked = entry.IsLocked(nowMs);
				tracker = entry;
			}
			if (peerLocked)
			{
				// The response is written outside the lock so a slow peer can
				// never block Stop() or another request.
				SendResponse(
					socket, 429, "Too Many Requests", "text/plain; charset=utf-8", PortalSubmitMessage(PortalSubmitResult::LockedOut));
				return;
			}

			PortalSubmission submission;
			const PortalSubmitResult result = ValidateSubmission(body, query, pin, tracker.IsLocked(nowMs), submission);
			if (result != PortalSubmitResult::Ok)
			{
				if (result == PortalSubmitResult::BadPin)
				{
					// Only a wrong PIN counts towards the lockout; a request that
					// carried the right PIN but incomplete fields is the user's
					// mistake, not a brute-force attempt.
					std::lock_guard<std::mutex> lock(state->mtx);
					auto& entry = state->lockouts[peer];
					// Preserve any lockout that another request installed while
					// this request was in flight.
					if (!entry.IsLocked(nowMs))
						entry.NoteFailure(nowMs);
				}
				const int status = result == PortalSubmitResult::LockedOut ? 429 : 400;
				const char* statusText = result == PortalSubmitResult::LockedOut ? "Too Many Requests" : "Bad Request";
				SendResponse(socket, status, statusText, "text/plain; charset=utf-8", PortalSubmitMessage(result));
				return;
			}

			{
				std::lock_guard<std::mutex> lock(state->mtx);
				state->lockouts[peer].NoteSuccess();
			}

			if (submission.webhookUrl.empty())
				submission.webhookUrl = currentWebhookUrl;

			bool saved = false;
			try
			{
				// Persist through the existing callback (LocalState/PasswordVault).
				saved = onSave(submission);
			}
			catch (...)
			{
				saved = false;
			}
			if (!saved)
			{
				SendResponse(socket, 500, "Internal Server Error", "text/plain; charset=utf-8", "Failed to persist credentials");
				return;
			}

			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation))
					return;
				state->eaRemid = submission.eaRemid;
				state->eaSid = submission.eaSid;
				state->eaBearer = submission.eaBearer;
				state->steamTicket = submission.steamTicket;
				state->steamUsername = submission.steamUsername;
				state->steamDepotKey = submission.steamDepotKey;
				state->webhookUrl = submission.webhookUrl;
			}

			SendResponse(socket, 200, "OK", "text/plain; charset=utf-8", PortalSubmitMessage(PortalSubmitResult::Ok));

			// The portal has served its purpose after a successful save: stop
			// accepting new connections. This only closes the listener, so the
			// worker that is still writing the response is not disturbed and
			// there is no self-join deadlock.
			RequestStopListening(state);
		}

		void HandleQrBegin(
			const std::shared_ptr<PortalState>& state,
			uint64_t generation,
			StreamSocket socket,
			const std::string& body,
			const std::string& query)
		{
			(void)query;
			std::string pin;
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation))
					return;
				pin = state->pin;
			}

			// Parse form data for device name
			std::string deviceName = "Northstar Xbox";
			size_t pos = body.find("device=");
			if (pos != std::string::npos) {
				size_t end = body.find('&', pos);
				if (end == std::string::npos) end = body.size();
				deviceName = body.substr(pos + 7, end - pos - 7);
				// URL decode
				std::string decoded;
				for (size_t i = 0; i < deviceName.size(); ++i) {
					if (deviceName[i] == '%' && i + 2 < deviceName.size()) {
						int val = 0;
						sscanf(deviceName.substr(i + 1, 2).c_str(), "%x", &val);
						decoded += static_cast<char>(val);
						i += 2;
					} else if (deviceName[i] == '+') {
						decoded += ' ';
					} else {
						decoded += deviceName[i];
					}
				}
				deviceName = decoded;
			}

			// Start anonymous logon and QR session via SteamCmClient
			NS::Steam::SteamCmClient cm;
			if (!cm.Connect()) {
				SendResponse(socket, 503, "Service Unavailable", "application/json; charset=utf-8",
					R"({"error":"Failed to connect to Steam CM"})");
				return;
			}

			std::string cmError;
			if (!cm.LoginAnon(&cmError)) {
				cm.Disconnect();
				SendResponse(socket, 503, "Service Unavailable", "application/json; charset=utf-8",
					std::string(R"json({"error":"Anonymous logon failed: ")json") + cmError + ""}");
				return;
			}

			NS::Steam::SteamCmClient::QrSession qrSession;
			if (!cm.QrBegin(deviceName, qrSession, &cmError)) {
				cm.Disconnect();
				SendResponse(socket, 503, "Service Unavailable", "application/json; charset=utf-8",
					std::string(R"json({"error":"QR begin failed: ")json") + cmError + ""}");
				return;
			}

			// Store QR session and update state
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation))
					return;
				state->qrChallengeUrl = qrSession.challengeUrl;
				state->qrStatus = "waiting";
				state->qrError.clear();
				state->qrSession = qrSession;
				state->qrActive = true;
			}

			// Return challenge URL to client
			std::string response = std::string(R"json({"challenge_url":"")json") + qrSession.challengeUrl + ""}";
			SendResponse(socket, 200, "OK", "application/json; charset=utf-8", response);
		}

		void HandleQrPoll(
			const std::shared_ptr<PortalState>& state,
			uint64_t generation,
			StreamSocket socket,
			const std::string& body,
			const std::string& query)
		{
			(void)body;
			(void)query;
			NS::Steam::SteamCmClient::QrSession qrSession;
			bool hasSession = false;

			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation) || !state->qrActive)
					return;
				qrSession = state->qrSession;
				hasSession = true;
			}

			if (!hasSession) {
				SendResponse(socket, 400, "Bad Request", "application/json; charset=utf-8",
					R"({"status":"error","error":"No active QR session"})");
				return;
			}

			// Poll Steam CM for QR status
			NS::Steam::SteamCmClient cm;
			if (!cm.Connect()) {
				SendResponse(socket, 503, "Service Unavailable", "application/json; charset=utf-8",
					R"({"status":"error","error":"Failed to connect to Steam CM"})");
				return;
			}

			std::string cmError;
			if (!cm.LoginAnon(&cmError)) {
				cm.Disconnect();
				SendResponse(socket, 503, "Service Unavailable", "application/json; charset=utf-8",
					std::string(R"json({"status":"error","error":"Anonymous logon failed: ")json") + cmError + ""}");
				return;
			}

			std::string refreshToken;
			std::string accountName;
			NS::Steam::SteamCmClient::QrPollResult pollResult = cm.QrPoll(qrSession, refreshToken, accountName, &cmError);

			cm.Disconnect();

			std::string newStatus;
			std::string error;

			switch (pollResult) {
				case NS::Steam::SteamCmClient::QrPollResult::Waiting:
					newStatus = "waiting";
					break;
				case NS::Steam::SteamCmClient::QrPollResult::Scanned:
					newStatus = "scanned";
					break;
				case NS::Steam::SteamCmClient::QrPollResult::Approved:
					newStatus = "approved";
					break;
				case NS::Steam::SteamCmClient::QrPollResult::Expired:
					newStatus = "error";
					error = "QR code expired";
					break;
				case NS::Steam::SteamCmClient::QrPollResult::Canceled:
					newStatus = "error";
					error = "QR sign-in canceled";
					break;
				case NS::Steam::SteamCmClient::QrPollResult::Error:
					newStatus = "error";
					error = cmError.empty() ? "Unknown QR error" : cmError;
					break;
			}

			// Update state
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation))
					return;
				state->qrStatus = newStatus;
				if (!error.empty())
					state->qrError = error;
				if (newStatus == "approved") {
					state->qrActive = false;
					state->qrChallengeUrl.clear();
					state->qrSession = NS::Steam::SteamCmClient::QrSession{};
					// Store the refresh token and account name for use by DepotTransport
					state->steamTicket = refreshToken;
					state->steamUsername = accountName;
					// Persist QR-obtained credentials via the save callback
					LanTokenPortalSaveCallback onSave;
					{
						std::lock_guard<std::mutex> lock(state->mtx);
						onSave = state->onSave;
					}
					if (onSave) {
						PortalSubmission qrSubmission;
						qrSubmission.eaRemid = state->eaRemid;
						qrSubmission.eaSid = state->eaSid;
						qrSubmission.eaBearer = state->eaBearer;
						qrSubmission.steamTicket = refreshToken;
						qrSubmission.steamUsername = accountName;
						qrSubmission.steamDepotKey = state->steamDepotKey;
						qrSubmission.logsBearerToken = state->logsBearerToken;
						qrSubmission.webhookUrl = state->webhookUrl;
						qrSubmission.clearLogsBearerToken = false;
						// Fire-and-forget the save; don't block the poll response
						try {
							onSave(qrSubmission);
						} catch (...) {
						}
					}
				}
			}

			std::string response = R"json({"status":")json" + newStatus + R"json(")json";
			if (!error.empty())
				response += R"json(,"error":")json" + error + R"json(")json";
			if (!refreshToken.empty())
				response += R"json(,"refresh_token":"REDACTED")json";
			response += "}";
			SendResponse(socket, 200, "OK", "application/json; charset=utf-8", response);
		}

		void HandleQrCancel(
			const std::shared_ptr<PortalState>& state,
			uint64_t generation,
			StreamSocket socket,
			const std::string& body,
			const std::string& query)
		{
			(void)body;
			(void)query;
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (!state->IsCurrent(generation))
					return;
				state->qrChallengeUrl.clear();
				state->qrStatus = "idle";
				state->qrError.clear();
				state->qrSession = NS::Steam::SteamCmClient::QrSession{};
				state->qrActive = false;
			}
			SendResponse(socket, 200, "OK", "application/json; charset=utf-8", R"({"status":"canceled"})");
		}

		void HandleClient(const std::shared_ptr<PortalState>& state, uint64_t generation, StreamSocket socket)
		{
			const std::string peer = PeerKey(socket);
			const std::string socketKey = peer + "#" + std::to_string(reinterpret_cast<uintptr_t>(winrt::get_abi(socket)));
			bool stale = false;
			{
				// Registration and the staleness check happen under the same
				// lock as Stop(), so either Stop() sees this socket and closes
				// it, or this worker notices the stopped state and closes it.
				std::lock_guard<std::mutex> lock(state->mtx);
				state->openSockets[socketKey] = socket;
				stale = !state->IsCurrent(generation);
			}
			if (stale)
			{
				try
				{
					socket.Close();
				}
				catch (...)
				{
				}
				return;
			}

			HttpRequestParser parser;
			bool requestComplete = false;
			bool tooLarge = false;

			try
			{
				// One reader for the whole request: the Partial option makes
				// every read return as soon as at least one byte is available,
				// so the parser sees the request in however many fragments the
				// peer chose to send it.
				DataReader reader(socket.InputStream());
				reader.InputStreamOptions(winrt::Windows::Storage::Streams::InputStreamOptions::Partial);

				while (state->IsCurrent(generation))
				{
					const uint32_t read = reader.LoadAsync(kReceiveChunkBytes).get();
					if (read == 0)
						break;
					std::string chunk;
					chunk.resize(read);
					reader.ReadBytes(winrt::array_view<uint8_t>(reinterpret_cast<uint8_t*>(chunk.data()), read));
					const PortalHttpStatus status = parser.Feed(chunk);
					if (status == PortalHttpStatus::Complete)
					{
						requestComplete = true;
						break;
					}
					if (status == PortalHttpStatus::Invalid || status == PortalHttpStatus::TooLarge)
					{
						tooLarge = status == PortalHttpStatus::TooLarge;
						break;
					}
				}
			}
			catch (...)
			{
				// A closed or reset connection ends the request; the parser
				// state tells whether a complete request was received.
			}

			if (state->IsCurrent(generation))
			{
				try
				{
					if (tooLarge)
						SendResponse(socket, 413, "Payload Too Large", "text/plain; charset=utf-8", "Request too large");
					else if (!requestComplete)
						SendResponse(socket, 400, "Bad Request", "text/plain; charset=utf-8", "Malformed request");
					else
					{
						const HttpRequest& request = parser.Request();
						switch (RoutePortalRequest(request.method, request.path))
						{
						case PortalRoute::Form:
							ServeForm(state, generation, socket);
							break;
						case PortalRoute::Submit:
							HandleSubmit(state, generation, socket, request.body, request.query);
							break;
						case PortalRoute::QrBegin:
							HandleQrBegin(state, generation, socket, request.body, request.query);
							break;
						case PortalRoute::QrPoll:
							HandleQrPoll(state, generation, socket, request.body, request.query);
							break;
						case PortalRoute::QrCancel:
							HandleQrCancel(state, generation, socket, request.body, request.query);
							break;
						case PortalRoute::NotFound:
						default:
							SendResponse(socket, 404, "Not Found", "text/plain; charset=utf-8", "Not found");
							break;
						}
					}
				}
				catch (...)
				{
				}
			}

			try
			{
				socket.Close();
			}
			catch (...)
			{
			}
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				state->openSockets.erase(socketKey);
			}
		}

		void OnConnection(const std::shared_ptr<PortalState>& state, uint64_t generation, StreamSocket socket)
		{
			// The listener callback only validates state and starts a bounded
			// worker. It never blocks the WinRT callback queue.
			if (!state->IsCurrent(generation))
			{
				try
				{
					socket.Close();
				}
				catch (...)
				{
				}
				return;
			}

			if (state->clients.fetch_add(1, std::memory_order_acq_rel) >= kMaxClients)
			{
				state->clients.fetch_sub(1, std::memory_order_acq_rel);
				try
				{
					socket.Close();
				}
				catch (...)
				{
				}
				return;
			}

			auto worker = std::make_shared<PortalWorker>();
			const std::shared_ptr<std::atomic<bool>> done = worker->done;
			try
			{
				worker->thread = std::thread(
					[state, generation, socket, done]()
					{
						try
						{
							HandleClient(state, generation, socket);
						}
						catch (...)
						{
						}
						state->clients.fetch_sub(1, std::memory_order_acq_rel);
						done->store(true, std::memory_order_release);
					});
			}
			catch (...)
			{
				// The thread could not be started: release the client slot and
				// close the socket so the peer is not left hanging.
				state->clients.fetch_sub(1, std::memory_order_acq_rel);
				try
				{
					socket.Close();
				}
				catch (...)
				{
				}
				return;
			}

			std::lock_guard<std::mutex> lock(state->mtx);
			// Reap workers that already finished; a worker that is still running
			// is left for a later reap or for Stop().
			for (auto it = state->workers.begin(); it != state->workers.end();)
			{
				if ((*it)->done->load(std::memory_order_acquire))
				{
					if ((*it)->thread.joinable())
						(*it)->thread.join();
					it = state->workers.erase(it);
				}
				else
				{
					++it;
				}
			}
			state->workers.push_back(worker);
		}

		// Publishes the bind result exactly once so Start() can return.
		void FinishBind(const std::shared_ptr<PortalState>& state, uint64_t generation, bool bound);

		void BindLoop(const std::shared_ptr<PortalState>& state, uint64_t generation)
		{
			bool bound = false;
			try
			{
				StreamSocketListener listener;
				listener.ConnectionReceived(
					[state, generation](StreamSocketListener const&, StreamSocketListenerConnectionReceivedEventArgs const& args)
					{ OnConnection(state, generation, args.Socket()); });

				{
					std::lock_guard<std::mutex> lock(state->mtx);
					if (!state->IsCurrent(generation))
						return;
					// Publish the listener before binding so Stop() can cancel a
					// bind that is still in flight.
					state->listener = listener;
				}

				// Bind the fixed LAN portal service name. Microsoft documents
				// BindServiceNameAsync as binding all local IP addresses on the
				// given TCP service name/port. The wait is bounded so a stalled
				// bind cannot wedge the launcher forever; on timeout the
				// listener is closed and the portal reports that it is not
				// running.
				winrt::Windows::Foundation::IAsyncAction bind = listener.BindServiceNameAsync(winrt::to_hstring(kPortalServiceName));

				auto signal = std::make_shared<AsyncSignal>();
				bind.Completed([signal](winrt::Windows::Foundation::IAsyncAction const&, winrt::Windows::Foundation::AsyncStatus)
							   { signal->Signal(); });
				{
					std::lock_guard<std::mutex> lock(state->mtx);
					state->bindSignal = signal;
				}

				const bool signalled = signal->WaitFor(kBindWaitTimeout);
				{
					std::lock_guard<std::mutex> lock(state->mtx);
					if (state->bindSignal == signal)
						state->bindSignal = nullptr;
				}

				if (!signalled)
				{
					WriteStartupTrace("Portal: StreamSocketListener bind timed out");
					// Closing the listener cancels the in-flight bind.
					CloseListener(listener);
					FinishBind(state, generation, false);
					return;
				}

				// Stop() may have woken the bind while it was still in flight.
				if (!state->IsCurrent(generation))
				{
					CloseListener(listener);
					return;
				}

				// A failed or cancelled bind throws when the result is read.
				bind.get();
				bound = true;
			}
			catch (const winrt::hresult_error& error)
			{
				char code[16] = {};
				std::snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned int>(error.code()));
				WriteStartupTrace("Portal: StreamSocketListener bind failed hr=" + std::string(code));
			}
			catch (...)
			{
				WriteStartupTrace("Portal: StreamSocketListener bind failed");
			}

			FinishBind(state, generation, bound);
		}

		void FinishBind(const std::shared_ptr<PortalState>& state, uint64_t generation, bool bound)
		{
			{
				std::lock_guard<std::mutex> lock(state->mtx);
				if (state->generation.load(std::memory_order_acquire) == generation)
				{
					state->running = bound;
					state->starting = false;
					if (!bound)
						state->listener = nullptr;
				}
			}
			state->cv.notify_all();
		}
	} // namespace

	class LanTokenPortal
	{
	public:
		using SaveCallback = LanTokenPortalSaveCallback;

		LanTokenPortal()
			: m_state(std::make_shared<PortalState>())
		{
		}
		~LanTokenPortal()
		{
			// Mark the shared state destroyed first so any late WinRT callback
			// becomes a no-op instead of touching a torn-down portal.
			m_state->destroyed.store(true, std::memory_order_release);
			Stop();
		}

		void Start(SaveCallback onSave, bool hasLogsBearerToken, std::string_view webhookUrl)
		{
			// Join any previous bind attempt before taking the state lock; the
			// bind thread needs that lock to publish its result.
			if (m_bindThread.joinable() && m_bindThread.get_id() != std::this_thread::get_id())
				m_bindThread.join();

			std::unique_lock<std::mutex> lock(m_state->mtx);
			if (m_state->running || m_state->starting)
				return;

			const std::string pin = GeneratePin();
			if (pin.size() != static_cast<std::size_t>(kPortalPinDigits))
			{
				WriteStartupTrace("Portal: secure PIN generation failed");
				return;
			}

			m_state->onSave = std::move(onSave);
			m_state->pin = pin;
			m_state->ip = GetLanIp();
			m_state->url = BuildPortalUrl(m_state->ip);
			m_state->hasLogsBearerToken = hasLogsBearerToken;
			m_state->webhookUrl = webhookUrl;
			// Load logs bearer token from credential store for portal form
			{
				CredentialStore store;
				const auto settings = store.LoadLogUploadSettings();
				m_state->logsBearerToken = settings.bearerToken;
			}
			m_state->lockouts.clear();
			m_state->starting = true;
			m_state->running = false;
			const uint64_t generation = m_state->generation.fetch_add(1, std::memory_order_acq_rel) + 1;

			m_bindThread = std::thread([state = m_state, generation]() { BindLoop(state, generation); });

			// Wait (bounded) for the bind result so Running() reflects reality
			// for the caller. The wait is on a condition variable, never on a
			// WinRT continuation, so it cannot deadlock the UI thread.
			m_state->cv.wait_for(lock, kBindWaitTimeout, [state = m_state]() { return !state->starting; });
		}

		void Stop()
		{
			StreamSocketListener listener = nullptr;
			std::vector<StreamSocket> sockets;
			std::shared_ptr<AsyncSignal> bindSignal;
			{
				std::lock_guard<std::mutex> lock(m_state->mtx);
				m_state->running = false;
				m_state->starting = false;
				// Bump the generation so callbacks that are already queued observe
				// the stopped state and return without touching the object.
				m_state->generation.fetch_add(1, std::memory_order_acq_rel);
				listener = std::exchange(m_state->listener, nullptr);
				bindSignal = std::exchange(m_state->bindSignal, nullptr);
				for (auto& entry : m_state->openSockets)
					sockets.push_back(entry.second);
				m_state->openSockets.clear();
			}
			m_state->cv.notify_all();
			// Wake a bind that is still in flight so the join below does not
			// wait for the full bind timeout.
			if (bindSignal)
				bindSignal->Signal();

			CloseListener(listener);
			// Closing an accepted socket aborts its pending reads so workers can
			// finish instead of blocking the shutdown.
			for (auto& socket : sockets)
			{
				try
				{
					socket.Close();
				}
				catch (...)
				{
				}
			}

			if (m_bindThread.joinable() && m_bindThread.get_id() != std::this_thread::get_id())
				m_bindThread.join();

			m_state->onSave = nullptr;
			{
				std::lock_guard<std::mutex> lock(m_state->mtx);
				m_state->pin.clear();
				m_state->url.clear();
			}

			// Drain the workers in a loop: a connection that was accepted just
			// before the generation was bumped can register a worker while the
			// first pass is running.
			for (;;)
			{
				std::vector<std::shared_ptr<PortalWorker>> workers;
				{
					std::lock_guard<std::mutex> lock(m_state->mtx);
					workers.swap(m_state->workers);
				}
				if (workers.empty())
					break;
				for (auto& worker : workers)
				{
					// A worker that called Stop() itself is skipped; joining it
					// from inside the worker would deadlock.
					if (worker->thread.joinable() && worker->thread.get_id() != std::this_thread::get_id())
						worker->thread.join();
				}
			}
		}

		bool Running() const
		{
			std::lock_guard<std::mutex> lock(m_state->mtx);
			return m_state->running;
		}
		std::string Url() const
		{
			std::lock_guard<std::mutex> lock(m_state->mtx);
			return m_state->url;
		}
		std::string Pin() const
		{
			std::lock_guard<std::mutex> lock(m_state->mtx);
			return m_state->pin;
		}

	private:
		std::shared_ptr<PortalState> m_state;
		std::thread m_bindThread;
	};

} // namespace northstar::uwp

// ---------------------------------------------------------------------
// C-style API for UwpApp.cpp (avoids exposing the class in the header)
// ---------------------------------------------------------------------
namespace northstar::uwp
{
	static LanTokenPortal g_portal;

	void StartLanTokenPortal(LanTokenPortal::SaveCallback onSave, bool hasLogsBearerToken, std::string_view webhookUrl)
	{
		g_portal.Start(std::move(onSave), hasLogsBearerToken, webhookUrl);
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
