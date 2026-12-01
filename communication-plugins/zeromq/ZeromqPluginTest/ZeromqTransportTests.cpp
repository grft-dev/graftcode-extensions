#include <gtest/gtest.h>

#include "TransportPluginAbi.h"
#include "TransportZeromq.h"
#include "ZeromqClient.h"
#include "ZeromqServer.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

extern "C" TransportPluginChannel* CreateTransport(
	const char* ipAddress,
	unsigned short port,
	const char* configSource,
	char** errorMessage);
extern "C" void DestroyTransport(TransportPluginChannel* channel);
extern "C" int32_t TransportSendCommand(
	TransportPluginChannel* channel,
	const unsigned char* message,
	int32_t messageLen,
	unsigned char** response,
	int32_t* responseLen);
extern "C" void TransportFreeBuffer(void* buffer);
extern "C" GraftcodeGateway::IServer* CreateServer();
extern "C" void DestroyServer(GraftcodeGateway::IServer* server);

namespace {
	using Graftcode::Plugins::Zeromq::ApplyConfigSource;
	using Graftcode::Plugins::Zeromq::IsPluginName;
	using Graftcode::Plugins::Zeromq::TransportZeromq;
	using Graftcode::Plugins::Zeromq::ZeromqClientConfig;
	using Graftcode::Plugins::Zeromq::ZeromqServer;

#ifdef _WIN32
	using SocketHandle = SOCKET;
	constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
	using SocketHandle = int;
	constexpr SocketHandle kInvalidSocket = -1;
#endif

	class TcpProbe
	{
	public:
		TcpProbe()
		{
#ifdef _WIN32
			WSADATA data{};
			WSAStartup(MAKEWORD(2, 2), &data);
#endif
			listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (listen_ == kInvalidSocket) {
				throw std::runtime_error("probe socket failed");
			}
			int reuse = 1;
			::setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			address.sin_port = 0;
			if (::bind(listen_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
				throw std::runtime_error("probe bind failed");
			}
			if (::listen(listen_, 8) != 0) {
				throw std::runtime_error("probe listen failed");
			}
#ifdef _WIN32
			int length = sizeof(address);
#else
			socklen_t length = sizeof(address);
#endif
			if (::getsockname(listen_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
				throw std::runtime_error("probe getsockname failed");
			}
			port_ = ntohs(address.sin_port);
		}

		~TcpProbe()
		{
			if (listen_ != kInvalidSocket) {
#ifdef _WIN32
				closesocket(listen_);
#else
				::close(listen_);
#endif
			}
		}

		unsigned short Port() const { return port_; }

		bool WaitForConnection(std::chrono::milliseconds timeout)
		{
			fd_set readSet;
			FD_ZERO(&readSet);
			FD_SET(listen_, &readSet);
			timeval tv{};
			tv.tv_sec = static_cast<long>(timeout.count() / 1000);
			tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
#ifdef _WIN32
			const int ready = ::select(0, &readSet, nullptr, nullptr, &tv);
#else
			const int ready = ::select(listen_ + 1, &readSet, nullptr, nullptr, &tv);
#endif
			if (ready <= 0) {
				return false;
			}
			const SocketHandle accepted = ::accept(listen_, nullptr, nullptr);
			if (accepted == kInvalidSocket) {
				return false;
			}
#ifdef _WIN32
			closesocket(accepted);
#else
			::close(accepted);
#endif
			return true;
		}

	private:
		SocketHandle listen_{ kInvalidSocket };
		unsigned short port_{ 0 };
	};

	bool EchoProcess(
		const unsigned char* requestData,
		std::size_t requestSize,
		GraftcodeGateway::IServer::WriteResponseFn writeResponse,
		void* writeContext)
	{
		if (writeResponse != nullptr) {
			writeResponse(writeContext, requestData, requestSize);
		}
		return true;
	}

	bool AcceptProcess(const unsigned char*, std::size_t, GraftcodeGateway::IServer::WriteResponseFn, void*)
	{
		return true;
	}
}

TEST(ZeromqConfig, AppliesDefaultsAndKeepsEmptyPortFromCaller) {
	ZeromqClientConfig defaults;
	ApplyConfigSource("", defaults);
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 5555);
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);

	ZeromqClientConfig fromCaller;
	fromCaller.host = "10.0.0.8";
	fromCaller.port = 4242;
	ApplyConfigSource(R"({"name":"ZeromqPlugin","rpcTimeoutMs":1500})", fromCaller);
	EXPECT_EQ(fromCaller.host, "10.0.0.8");
	EXPECT_EQ(fromCaller.port, 4242);
	EXPECT_EQ(fromCaller.rpcTimeoutMs, 1500u);
	EXPECT_EQ(fromCaller.name, "ZeromqPlugin");

	ApplyConfigSource(R"({"host":"broker.internal","port":5556})", fromCaller);
	EXPECT_EQ(fromCaller.host, "broker.internal");
	EXPECT_EQ(fromCaller.port, 5556);

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "libZeromqPlugin",
					"host": "files.example",
					"port": 5557,
					"rpcTimeoutMs": 900
				}
			}
		}
	})";
	ZeromqClientConfig nested;
	ApplyConfigSource(wrapped, nested);
	EXPECT_EQ(nested.name, "libZeromqPlugin");
	EXPECT_EQ(nested.host, "files.example");
	EXPECT_EQ(nested.port, 5557);
	EXPECT_EQ(nested.rpcTimeoutMs, 900u);

	const auto path = std::filesystem::temp_directory_path() / "zeromq-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"ZeromqPlugin","host":"from.file","port":5558})";
	}
	ZeromqClientConfig fromFile;
	ApplyConfigSource(path.string(), fromFile);
	EXPECT_EQ(fromFile.name, "ZeromqPlugin");
	EXPECT_EQ(fromFile.host, "from.file");
	EXPECT_EQ(fromFile.port, 5558);
	std::filesystem::remove(path);

	EXPECT_TRUE(IsPluginName("ZeromqPlugin"));
	EXPECT_TRUE(IsPluginName("libZeromqPlugin"));
	EXPECT_FALSE(IsPluginName("OtherPlugin"));
	EXPECT_FALSE(IsPluginName("MalamutePlugin"));
}

TEST(ZeromqServer, ConfigureValidatesNameWithoutBinding) {
	TcpProbe probe;
	ZeromqServer server;
	EXPECT_THROW(server.configure("{}", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"ZeromqPlugin"})", nullptr), std::runtime_error);

	const std::string json = std::string(R"({"name":"ZeromqPlugin","host":"127.0.0.1","port":)")
		+ std::to_string(probe.Port()) + "}";
	EXPECT_NO_THROW(server.configure(json.c_str(), AcceptProcess));
	EXPECT_FALSE(probe.WaitForConnection(std::chrono::milliseconds(300)));
	EXPECT_NO_THROW(server.configure(R"({"name":"libZeromqPlugin"})", AcceptProcess));
}

TEST(ZeromqTransport, CreateTransportDoesNotConnectUntilSendCommand) {
	TcpProbe probe;
	const std::string json = std::string(R"({"name":"ZeromqPlugin","host":"127.0.0.1","rpcTimeoutMs":800,"port":)")
		+ std::to_string(probe.Port()) + "}";
	char* error = nullptr;
	TransportPluginChannel* channel = CreateTransport("127.0.0.1", probe.Port(), json.c_str(), &error);
	ASSERT_NE(channel, nullptr);
	EXPECT_EQ(error, nullptr);
	EXPECT_FALSE(probe.WaitForConnection(std::chrono::milliseconds(300)));

	std::thread sender([&] {
		unsigned char payload = 0x2a;
		unsigned char* response = nullptr;
		int32_t responseLen = 0;
		TransportSendCommand(channel, &payload, 1, &response, &responseLen);
		TransportFreeBuffer(response);
	});
	EXPECT_TRUE(probe.WaitForConnection(std::chrono::seconds(3)));
	sender.join();
	DestroyTransport(channel);
}

TEST(ZeromqTransport, SendCommandRejectsInvalidPayloadArguments) {
	TransportZeromq transport("127.0.0.1", 1, R"({"name":"ZeromqPlugin","rpcTimeoutMs":200})");
	byte sample = 0x01;
	for (const auto& [payload, length] : {
		std::pair<byte*, int32_t>{ nullptr, -1 },
		std::pair<byte*, int32_t>{ nullptr, 0 },
		std::pair<byte*, int32_t>{ nullptr, 8 },
		std::pair<byte*, int32_t>{ &sample, -5 },
		}) {
		try {
			transport.SendCommand(payload, length);
			FAIL() << "SendCommand should reject invalid payload arguments";
		}
		catch (const std::runtime_error& error) {
			EXPECT_STREQ(error.what(), "invalid ZeroMQ payload");
		}
	}
}

TEST(ZeromqTransport, LiveEcho) {
	const char* live = std::getenv("ZEROMQ_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "ZEROMQ_LIVE is not set; in-process round-trip is opt-in";
	}

	unsigned short port = 0;
	{
		TcpProbe probe;
		port = probe.Port();
	}
	const std::string config = std::string(R"({"name":"ZeromqPlugin","host":"127.0.0.1","rpcTimeoutMs":30000,"port":)")
		+ std::to_string(port) + "}";
	GraftcodeGateway::IServer* server = CreateServer();
	ASSERT_NE(server, nullptr);
	ASSERT_NO_THROW(server->configure(config.c_str(), EchoProcess));
	std::thread serverThread([&server] { server->start(); });
	struct JoinServer {
		GraftcodeGateway::IServer* server;
		std::thread& thread;
		~JoinServer()
		{
			server->stop();
			if (thread.joinable()) {
				thread.join();
			}
			DestroyServer(server);
		}
	} joinServer{ server, serverThread };

	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	const std::vector<byte> payload{ 'e', 'c', 'h', 'o', '\n', '\0', '!' };
	TransportZeromq transport("127.0.0.1", port, config);
	const std::vector<byte> actual = transport.SendCommand(
		const_cast<byte*>(payload.data()),
		static_cast<int32_t>(payload.size()));
	EXPECT_EQ(actual, payload);
}
