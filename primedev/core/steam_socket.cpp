// Platform byte streams for the Steam CM client.
//
// Windows builds use Windows.Networking.Sockets.StreamSocket so the transport
// runs inside an AppContainer (raw sockets and WinSock are unavailable there).
// Non-Windows builds use a plain BSD socket so the protocol code can be unit
// tested on the host toolchain.

#include "steam_cm_client.h"

#include <cstdint>
#include <cstring>
#include <iomanip>
#include <sstream>

#if defined(_WIN32)
#include <windows.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace NS::Steam
{
	namespace
	{
#if defined(_WIN32)
		void LogHResult(const CmLogCallback& log, const char* operation, const winrt::hresult_error& error)
		{
			if (!log)
				return;
			std::ostringstream message;
			message << "CM socket: " << operation << " hresult=0x" << std::hex << std::uppercase << std::setfill('0')
					<< std::setw(8) << static_cast<std::uint32_t>(error.code());
			log(message.str());
		}

		// StreamSocket-backed byte stream (AppContainer safe).
		class WinRtByteStream;

		// This helper deliberately contains no C++ objects with destructors. MSVC
		// does not allow __try in functions that require C++ object unwinding.
		static std::int64_t ConnectWithSEH(WinRtByteStream* stream, const std::string& host, std::uint16_t port, std::string* error);

		class WinRtByteStream final : public IByteStream
		{
		public:
			explicit WinRtByteStream(const CmLogCallback& log)
				: m_log(log)
			{
			}

			bool Connect(const std::string& host, std::uint16_t port, std::string* error)
			{
				const std::int64_t sehResult = ConnectWithSEH(this, host, port, error);
				if (sehResult > 0)
				{
					m_socket = nullptr;
					if (error)
					{
						std::ostringstream message;
						message << "Failed to connect to the Steam CM (SEH 0x" << std::hex << std::uppercase << std::setfill('0')
								<< std::setw(8) << static_cast<std::uint32_t>(sehResult) << ')';
						*error = message.str();
					}
					return false;
				}

				return sehResult == 0;
			}

			std::size_t Read(std::uint8_t* buffer, std::size_t size, std::uint32_t timeoutMs) override
			{
				if (!m_socket || size == 0)
					return 0;
				try
				{
					winrt::Windows::Storage::Streams::DataReader reader(m_socket.InputStream());
					std::uint32_t bytesLoaded = 0;
					if (timeoutMs > 0)
					{
						auto loadOp = reader.LoadAsync(static_cast<std::uint32_t>(size));
						const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
						while (loadOp.Status() == winrt::Windows::Foundation::AsyncStatus::Started &&
						       std::chrono::steady_clock::now() < deadline)
						{
							std::this_thread::sleep_for(std::chrono::milliseconds(10));
						}
						if (loadOp.Status() == winrt::Windows::Foundation::AsyncStatus::Started)
						{
							loadOp.Cancel();
							if (m_log)
								m_log(
									"CM socket: read timeout requested=" + std::to_string(size) +
									" timeoutMs=" + std::to_string(timeoutMs));
							return 0; // timeout
						}
						// loadOp completed; get the result
						bytesLoaded = loadOp.get();
					}
					else
					{
						// No timeout: blocking wait
						bytesLoaded = reader.LoadAsync(static_cast<std::uint32_t>(size)).get();
					}
					if (bytesLoaded == 0)
					{
						if (m_log)
							m_log("CM socket: read closed requested=" + std::to_string(size));
						return 0;
					}
					winrt::array_view<std::uint8_t> dataView(buffer, bytesLoaded);
					reader.ReadBytes(dataView);
					reader.DetachStream();
					return static_cast<std::size_t>(bytesLoaded);
				}
				catch (const winrt::hresult_error& e)
				{
					LogHResult(m_log, "read failed", e);
					return 0;
				}
				catch (...)
				{
					if (m_log)
						m_log("CM socket: read failed hresult=unavailable");
					return 0;
				}
			}

			bool Write(const std::uint8_t* buffer, std::size_t size) override
			{
				if (!m_socket || size == 0)
					return true;
				try
				{
					winrt::Windows::Storage::Streams::DataWriter writer(m_socket.OutputStream());
					// WriteBytes takes an array_view
					writer.WriteBytes(winrt::array_view<const std::uint8_t>(buffer, size));
					writer.StoreAsync().get();
					writer.FlushAsync().get();
					// DataWriter also owns its output stream by default. Detach it so
					// the writer cannot close the socket when it goes out of scope.
					writer.DetachStream();
					return true;
				}
				catch (const winrt::hresult_error& e)
				{
					LogHResult(m_log, "write failed", e);
					return false;
				}
				catch (...)
				{
					if (m_log)
						m_log("CM socket: write failed hresult=unavailable");
					return false;
				}
			}

			void Close() override
			{
				try
				{
					if (m_socket)
					{
						m_socket.Close();
						m_socket = nullptr;
					}
				}
				catch (...)
				{
				}
			}

		private:
			friend std::int64_t ConnectWithSEH(WinRtByteStream* stream, const std::string& host, std::uint16_t port, std::string* error);

			bool ConnectCore(const std::string& host, std::uint16_t port, std::string* error)
			{
				try
				{
					m_socket = winrt::Windows::Networking::Sockets::StreamSocket();
					winrt::Windows::Networking::HostName hostName {winrt::to_hstring(host)};
					// ConnectAsync takes (HostName, hstring) for port - convert port to string
					m_socket.ConnectAsync(hostName, winrt::to_hstring(std::to_string(port))).get();
					return true;
				}
				catch (const winrt::hresult_error& e)
				{
					LogHResult(m_log, "connect failed", e);
					if (error)
						*error = "Failed to connect to the Steam CM: " + winrt::to_string(e.message());
					return false;
				}
				catch (const std::exception& e)
				{
					if (error)
						*error = "Failed to connect to the Steam CM: " + std::string(e.what());
					return false;
				}
			}

			winrt::Windows::Networking::Sockets::StreamSocket m_socket {nullptr};
			CmLogCallback m_log;
		};

		static std::int64_t ConnectWithSEH(WinRtByteStream* stream, const std::string& host, std::uint16_t port, std::string* error)
		{
			__try
			{
				return stream->ConnectCore(host, port, error) ? 0 : -1;
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
				return static_cast<std::int64_t>(GetExceptionCode());
			}
		}
#else
		// BSD socket byte stream (host builds only).
		class PosixByteStream final : public IByteStream
		{
		public:
			bool Connect(const std::string& host, std::uint16_t port, std::string* error)
			{
				m_socket = ::socket(AF_INET, SOCK_STREAM, 0);
				if (m_socket < 0)
				{
					if (error)
						*error = "Failed to create a socket for the Steam CM";
					return false;
				}

				addrinfo hints {};
				hints.ai_family = AF_INET;
				hints.ai_socktype = SOCK_STREAM;
				addrinfo* results = nullptr;
				const std::string portText = std::to_string(port);
				if (::getaddrinfo(host.c_str(), portText.c_str(), &hints, &results) != 0 || !results)
				{
					if (error)
						*error = "Failed to resolve the Steam CM host";
					if (results)
						::freeaddrinfo(results);
					::close(m_socket);
					m_socket = -1;
					return false;
				}

				bool connected = false;
				for (addrinfo* candidate = results; candidate != nullptr; candidate = candidate->ai_next)
				{
					if (::connect(m_socket, candidate->ai_addr, static_cast<socklen_t>(candidate->ai_addrlen)) == 0)
					{
						connected = true;
						break;
					}
				}
				::freeaddrinfo(results);

				if (!connected)
				{
					if (error)
						*error = "Failed to connect to the Steam CM";
					::close(m_socket);
					m_socket = -1;
					return false;
				}

				int noDelay = 1;
				::setsockopt(m_socket, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
				return true;
			}

			std::size_t Read(std::uint8_t* buffer, std::size_t size, std::uint32_t timeoutMs) override
			{
				if (m_socket < 0 || size == 0)
					return 0;
			
			if (timeoutMs > 0)
			{
				fd_set readSet;
				FD_ZERO(&readSet);
				FD_SET(m_socket, &readSet);
				timeval tv;
				tv.tv_sec = timeoutMs / 1000;
				tv.tv_usec = (timeoutMs % 1000) * 1000;
				const int selectResult = ::select(m_socket + 1, &readSet, nullptr, nullptr, &tv);
				if (selectResult <= 0)
					return 0; // timeout or error
			}
			
			const ssize_t read = ::recv(m_socket, reinterpret_cast<char*>(buffer), size, 0);
			if (read <= 0)
				return 0;
			return static_cast<std::size_t>(read);
			}

			bool Write(const std::uint8_t* buffer, std::size_t size) override
			{
				if (m_socket < 0)
					return false;
				std::size_t offset = 0;
				while (offset < size)
				{
					const ssize_t written = ::send(m_socket, reinterpret_cast<const char*>(buffer + offset), size - offset, 0);
					if (written <= 0)
						return false;
					offset += static_cast<std::size_t>(written);
				}
				return true;
			}

			void Close() override
			{
				if (m_socket >= 0)
				{
					::close(m_socket);
					m_socket = -1;
				}
			}

		private:
			int m_socket = -1;
		};
#endif
	} // namespace

	std::unique_ptr<IByteStream> CreatePlatformByteStream(
		const std::string& host, std::uint16_t port, std::string* error, CmLogCallback log)
	{
#if defined(_WIN32)
		auto stream = std::make_unique<WinRtByteStream>(log);
		if (!stream->Connect(host, port, error))
			return nullptr;
		return stream;
#else
		(void)log;
		auto stream = std::make_unique<PosixByteStream>();
		if (!stream->Connect(host, port, error))
			return nullptr;
		return stream;
#endif
	}

} // namespace NS::Steam
