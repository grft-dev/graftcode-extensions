#include <gtest/gtest.h>

#include "MalamuteClient.h"
#include "MalamuteProtocol.h"
#include "MalamuteServer.h"
#include "TransportMalamute.h"
#include "TransportPluginAbi.h"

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

namespace {
	using Graftcode::Plugins::Malamute::ApplyConfigSource;
	using Graftcode::Plugins::Malamute::Decode;
	using Graftcode::Plugins::Malamute::Encode;
	using Graftcode::Plugins::Malamute::IsPluginName;
	using Graftcode::Plugins::Malamute::JoinContent;
	using Graftcode::Plugins::Malamute::MalamuteClientConfig;
	using Graftcode::Plugins::Malamute::MalamuteMessage;
	using Graftcode::Plugins::Malamute::MalamuteServer;
	using Graftcode::Plugins::Malamute::TransportMalamute;
	using Graftcode::Plugins::Malamute::kConnectionOpen;
	using Graftcode::Plugins::Malamute::kServiceSend;
	using Graftcode::Plugins::Malamute::kWireSignature;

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

TEST(MalamuteProtocol, SignatureAndRoundTrip) {
	MalamuteMessage open;
	open.id = kConnectionOpen;
	open.address = "client-1";
	const auto openFrames = Encode(open);
	ASSERT_GE(openFrames.size(), 1u);
	ASSERT_GE(openFrames[0].size(), 2u);
	EXPECT_EQ(openFrames[0][0], 0xAA);
	EXPECT_EQ(openFrames[0][1], static_cast<unsigned char>(kWireSignature & 0xFF));
	EXPECT_EQ(kWireSignature, static_cast<unsigned short>(0xAAA8));
	const MalamuteMessage decodedOpen = Decode(openFrames);
	EXPECT_EQ(decodedOpen.id, kConnectionOpen);
	EXPECT_EQ(decodedOpen.address, "client-1");

	MalamuteMessage request;
	request.id = kServiceSend;
	request.address = "graft";
	request.subject = "graft";
	request.tracker = "abc";
	request.timeout = 30000;
	request.content.push_back({ 'a', '\0', 'b', '\n' });
	const MalamuteMessage decoded = Decode(Encode(request));
	EXPECT_EQ(decoded.address, "graft");
	EXPECT_EQ(decoded.tracker, "abc");
	EXPECT_EQ(decoded.timeout, 30000u);
	EXPECT_EQ(JoinContent(decoded), request.content[0]);
}

TEST(MalamuteConfig, AppliesDefaultsAliasesAndWrappedPlugin) {
	MalamuteClientConfig defaults;
	ApplyConfigSource("", defaults);
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 9999);
	EXPECT_EQ(defaults.service, "graft");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);

	MalamuteClientConfig fromQueue;
	ApplyConfigSource(R"({"queue":"from-queue","rpcTimeoutMs":1500})", fromQueue);
	EXPECT_EQ(fromQueue.service, "from-queue");
	EXPECT_EQ(fromQueue.rpcTimeoutMs, 1500u);

	MalamuteClientConfig serviceWins;
	ApplyConfigSource(R"({"service":"primary","queue":"ignored"})", serviceWins);
	EXPECT_EQ(serviceWins.service, "primary");

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "MalamutePlugin",
					"host": "broker.internal",
					"port": 9991,
					"service": "graft.netcore"
				}
			}
		}
	})";
	MalamuteClientConfig nested;
	ApplyConfigSource(wrapped, nested);
	EXPECT_EQ(nested.name, "MalamutePlugin");
	EXPECT_EQ(nested.host, "broker.internal");
	EXPECT_EQ(nested.port, 9991);
	EXPECT_EQ(nested.service, "graft.netcore");

	const auto path = std::filesystem::temp_directory_path() / "malamute-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"libMalamutePlugin","host":"files.example","port":9992,"queue":"file-service"})";
	}
	MalamuteClientConfig fromFile;
	ApplyConfigSource(path.string(), fromFile);
	EXPECT_EQ(fromFile.name, "libMalamutePlugin");
	EXPECT_EQ(fromFile.host, "files.example");
	EXPECT_EQ(fromFile.port, 9992);
	EXPECT_EQ(fromFile.service, "file-service");
	std::filesystem::remove(path);

	EXPECT_TRUE(IsPluginName("MalamutePlugin"));
	EXPECT_TRUE(IsPluginName("libMalamutePlugin"));
	EXPECT_FALSE(IsPluginName("OtherPlugin"));
}

TEST(MalamuteServer, ConfigureValidatesNameWithoutConnecting) {
	TcpProbe probe;
	MalamuteServer server;
	EXPECT_THROW(server.configure("{}", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"MalamutePlugin"})", nullptr), std::runtime_error);

	const std::string json = std::string(R"({"name":"MalamutePlugin","host":"127.0.0.1","port":)")
		+ std::to_string(probe.Port()) + "}";
	EXPECT_NO_THROW(server.configure(json.c_str(), AcceptProcess));
	EXPECT_FALSE(probe.WaitForConnection(std::chrono::milliseconds(300)));
	EXPECT_NO_THROW(server.configure(R"({"name":"libMalamutePlugin","service":"graft"})", AcceptProcess));
}

TEST(MalamuteTransport, CreateTransportDoesNotConnectUntilSendCommand) {
	TcpProbe probe;
	const std::string json = std::string(R"({"name":"MalamutePlugin","host":"127.0.0.1","service":"graft","rpcTimeoutMs":800,"port":)")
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

TEST(MalamuteServer, StartOpensSocket) {
	TcpProbe probe;
	const std::string json = std::string(R"({"name":"MalamutePlugin","host":"127.0.0.1","service":"graft","rpcTimeoutMs":800,"port":)")
		+ std::to_string(probe.Port()) + "}";
	MalamuteServer server;
	ASSERT_NO_THROW(server.configure(json.c_str(), AcceptProcess));
	EXPECT_FALSE(probe.WaitForConnection(std::chrono::milliseconds(200)));

	std::thread serverThread([&server] { server.start(); });
	EXPECT_TRUE(probe.WaitForConnection(std::chrono::seconds(3)));
	server.stop();
	serverThread.join();
}

TEST(MalamuteTransport, SendCommandRejectsInvalidPayloadArguments) {
	TransportMalamute transport("127.0.0.1", 1, R"({"name":"MalamutePlugin","service":"graft","rpcTimeoutMs":200})");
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
			EXPECT_STREQ(error.what(), "invalid Malamute payload");
		}
	}
}

TEST(MalamuteTransport, LiveEcho) {
	const char* live = std::getenv("MALAMUTE_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "MALAMUTE_LIVE is not set; broker round-trip is opt-in";
	}

	const std::string service = "graft-echo";
	const std::string config = R"({"name":"MalamutePlugin","host":"127.0.0.1","port":9999,"rpcTimeoutMs":30000,"service":")"
		+ service + "\"}";
	MalamuteServer server;
	ASSERT_NO_THROW(server.configure(config.c_str(), EchoProcess));
	std::thread serverThread([&server] { server.start(); });
	struct JoinServer {
		MalamuteServer& server;
		std::thread& thread;
		~JoinServer()
		{
			server.stop();
			if (thread.joinable()) {
				thread.join();
			}
		}
	} joinServer{ server, serverThread };

	const std::vector<byte> payload{ 'e', 'c', 'h', 'o', '\n', '\0', '!' };
	std::vector<byte> actual;
	TransportMalamute transport("127.0.0.1", 9999, config);
	std::exception_ptr failure;
	for (int attempt = 0; attempt < 20; ++attempt) {
		try {
			actual = transport.SendCommand(const_cast<byte*>(payload.data()), static_cast<int32_t>(payload.size()));
			failure = nullptr;
			break;
		}
		catch (const std::exception&) {
			failure = std::current_exception();
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		}
	}
	if (failure) {
		std::rethrow_exception(failure);
	}
	EXPECT_EQ(actual, payload);
}
