// Platform byte streams for the Steam CM client.
//
// Windows builds use Windows.Networking.Sockets.StreamSocket so the transport
// runs inside an AppContainer (raw sockets and WinSock are unavailable there).
// Non-Windows builds use a plain BSD socket so the protocol code can be unit
// tested on the host toolchain.

#include "steam_cm_client.h"

#include <cstring>

#if defined(_WIN32)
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
		// StreamSocket-backed byte stream (AppContainer safe).
		class WinRtByteStream final : public IByteStream
		{
		public:
			bool Connect(const std::string& host, std::uint16_t port, std::string* error)
			{
				try
				{
					m_socket = winrt::Windows::Networking::Sockets::StreamSocket();
					winrt::Windows::Networking::HostName hostName{winrt::to_hstring(host)};
					m_socket.ConnectAsync(hostName, static_cast<std::uint16_t>(port)).get();
					return true;
				}
				catch (const winrt::hresult_error& e)
				{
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

			std::size_t Read(std::uint8_t* buffer, std::size_t size) override
			{
				if (!m_socket || size == 0)
					return 0;
				try
				{
					winrt::Windows::Storage::Streams::IBuffer winrtBuffer = winrt::Windows::Storage::Streams::Buffer(static_cast<std::uint32_t>(size));
					const std::uint32_t read = m_socket.InputStream().ReadAsync(winrtBuffer, static_cast<std::uint32_t>(size), winrt::Windows::Storage::Streams::BufferInputStreamOptions::None).get();
					if (read == 0)
						return 0;
					winrt::Windows::Storage::Streams::DataReader reader(winrtBuffer);
					reader.LoadAsync(read).get();
					reader.ReadBytes(buffer, read);
					return read;
				}
				catch (...)
				{
					return 0;
				}
			}

			bool Write(const std::uint8_t* buffer, std::size_t size) override
			{
				if (!m_socket || size == 0)
					return true;
				try
				{
					winrt::Windows::Storage::Streams::IBuffer winrtBuffer = winrt::Windows::Storage::Streams::Buffer(static_cast<std::uint32_t>(size));
					winrt::Windows::Storage::Streams::DataWriter writer(winrtBuffer);
					writer.WriteBytes(buffer, static_cast<std::uint32_t>(size));
					writer.StoreAsync().get();
					writer.FlushAsync().get();
					m_socket.OutputStream().WriteAsync(winrtBuffer).get();
					m_socket.OutputStream().FlushAsync().get();
					return true;
				}
				catch (...)
				{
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
			winrt::Windows::Networking::Sockets::StreamSocket m_socket {nullptr};
		};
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

			std::size_t Read(std::uint8_t* buffer, std::size_t size) override
			{
				if (m_socket < 0 || size == 0)
					return 0;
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

	std::unique_ptr<IByteStream> CreatePlatformByteStream(const std::string& host, std::uint16_t port, std::string* error)
	{
#if defined(_WIN32)
		auto stream = std::make_unique<WinRtByteStream>();
		if (!stream->Connect(host, port, error))
			return nullptr;
		return stream;
#else
		auto stream = std::make_unique<PosixByteStream>();
		if (!stream->Connect(host, port, error))
			return nullptr;
		return stream;
#endif
	}

} // namespace NS::Steam
