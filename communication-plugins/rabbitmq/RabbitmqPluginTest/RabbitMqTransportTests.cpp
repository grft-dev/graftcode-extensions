#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include "ITransport.h"
#include "TransportPluginAbi.h"
#include "RabbitMqClient.h"
#include "RabbitMqServer.h"
#include <map>
#include <shared_mutex>
#include <thread>
#include <mutex>
#include "TransportRabbitMq.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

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
	const char* kValidClientConfig = R"({
			"host": "127.0.0.1",
			"port": 5672,
			"queue": "gg",
			"user": "guest",
			"password": "guest",
			"vhost": "/",
			"rpcTimeoutMs": 30000
})";

	const std::vector<byte> kSamplePayload{
		0x03, 0x00, 0x00, 0x7f, 0x00, 0x00, 0x01, 0x28, 0x16, 0x08, 0x06, 0x00,
		0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01, 0x01, 0x13, 0x00, 0x00, 0x00,
		0x54, 0x65, 0x73, 0x74, 0x43, 0x6c, 0x61, 0x73, 0x73, 0x2e, 0x54, 0x65,
		0x73, 0x74, 0x43, 0x6c, 0x61, 0x73, 0x73
	};

	const std::vector<byte> kReadResponsePayload{
		0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x07, 0x01,
		0x01, 0x24, 0x00, 0x00, 0x00, 0x30, 0x39, 0x39, 0x34, 0x36, 0x36, 0x39,
		0x66, 0x2d, 0x32, 0x61, 0x31, 0x30, 0x2d, 0x34, 0x36, 0x65, 0x35, 0x2d,
		0x61, 0x39, 0x31, 0x61, 0x2d, 0x38, 0x38, 0x38, 0x34, 0x31, 0x63, 0x34,
		0x63, 0x33, 0x63, 0x62, 0x34
	};
}

void ExpectInvalidPayload(
	Graftcode::Plugins::Rabbitmq::TransportRabbitMq& transport,
	byte* payload,
	int32_t length)
{
	try {
		transport.SendCommand(payload, length);
		FAIL() << "SendCommand should reject invalid payload arguments";
	}
	catch (const std::runtime_error& error) {
		EXPECT_STREQ(error.what(), "invalid RabbitMQ payload");
	}
}

TEST(RabbitMqTransport, SendCommandRejectsInvalidPayloadArguments) {
	Graftcode::Plugins::Rabbitmq::TransportRabbitMq transport(
		"127.0.0.1",
		5672,
		kValidClientConfig);

	byte sample = 0x01;
	ExpectInvalidPayload(transport, nullptr, -1);
	ExpectInvalidPayload(transport, nullptr, 0);
	ExpectInvalidPayload(transport, nullptr, 8);
	ExpectInvalidPayload(transport, &sample, -5);

}

TEST(RabbitMqTransport, LiveRoundTrip) {
	if (std::getenv("RABBITMQ_LIVE") == nullptr) {
		GTEST_SKIP() << "RABBITMQ_LIVE is not set; broker round-trip is opt-in";
	}

	Graftcode::Plugins::Rabbitmq::TransportRabbitMq transport(
		"127.0.0.1",
		5672,
		kValidClientConfig);
	for (int i = 0; i < 300; ++i) {
		const std::vector<byte> actualResponse = transport.SendCommand(
			const_cast<byte*>(kSamplePayload.data()),
			static_cast<int32_t>(kSamplePayload.size()));
		EXPECT_EQ(actualResponse, kReadResponsePayload);
	}
}

namespace {

#ifdef _WIN32
	using TestSocket = SOCKET;
	constexpr TestSocket kInvalidTestSocket = INVALID_SOCKET;

	void CloseTestSocket(TestSocket socket) {
		if (socket != kInvalidTestSocket) {
			closesocket(socket);
		}
	}
#else
	using TestSocket = int;
	constexpr TestSocket kInvalidTestSocket = -1;

	void CloseTestSocket(TestSocket socket) {
		if (socket != kInvalidTestSocket) {
			::close(socket);
		}
	}
#endif

	class SocketLibrary {
	public:
		SocketLibrary() {
#ifdef _WIN32
			WSADATA data{};
			ready_ = WSAStartup(MAKEWORD(2, 2), &data) == 0;
#else
			ready_ = true;
#endif
		}

		~SocketLibrary() {
#ifdef _WIN32
			if (ready_) {
				WSACleanup();
			}
#endif
		}

		SocketLibrary(const SocketLibrary&) = delete;
		SocketLibrary& operator=(const SocketLibrary&) = delete;

		bool ready() const { return ready_; }

	private:
		bool ready_{ false };
	};

	bool WaitForAccept(TestSocket listenSocket, int timeoutMs) {
		fd_set readSet;
		FD_ZERO(&readSet);
		FD_SET(listenSocket, &readSet);
		timeval timeout{};
		timeout.tv_sec = timeoutMs / 1000;
		timeout.tv_usec = (timeoutMs % 1000) * 1000;
#ifdef _WIN32
		return ::select(0, &readSet, nullptr, nullptr, &timeout) > 0;
#else
		return ::select(listenSocket + 1, &readSet, nullptr, nullptr, &timeout) > 0;
#endif
	}

	void ResetPeer(TestSocket socket) {
		linger lin{};
		lin.l_onoff = 1;
		lin.l_linger = 0;
#ifdef _WIN32
		setsockopt(socket, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&lin), sizeof(lin));
#else
		setsockopt(socket, SOL_SOCKET, SO_LINGER, &lin, sizeof(lin));
#endif
		CloseTestSocket(socket);
	}

	bool IgnoreMessage(
		const unsigned char*,
		std::size_t,
		GraftcodeGateway::IServer::WriteResponseFn,
		void*) {
		return true;
	}

	std::atomic_bool g_oneWaySeen{ false };
	std::mutex g_oneWayMutex;
	std::vector<byte> g_oneWayPayload;

	bool RecordOneWay(
		const unsigned char* data,
		std::size_t size,
		GraftcodeGateway::IServer::WriteResponseFn,
		void*) {
		{
			std::lock_guard<std::mutex> lock(g_oneWayMutex);
			if (data == nullptr || size == 0) {
				g_oneWayPayload.clear();
			}
			else {
				g_oneWayPayload.assign(data, data + size);
			}
		}
		g_oneWaySeen.store(true);
		return true;
	}

}

TEST(RabbitMqTransport, DisconnectRetriesWithoutLeavingStart) {
	SocketLibrary sockets;
	ASSERT_TRUE(sockets.ready());

	const TestSocket listenSocket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	ASSERT_NE(listenSocket, kInvalidTestSocket);
	struct ListenCloser {
		TestSocket socket;
		~ListenCloser() { CloseTestSocket(socket); }
	} closeListen{ listenSocket };

	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = 0;
	ASSERT_EQ(::bind(listenSocket, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
	ASSERT_EQ(::listen(listenSocket, 8), 0);

	sockaddr_in bound{};
#ifdef _WIN32
	int boundLength = sizeof(bound);
#else
	socklen_t boundLength = sizeof(bound);
#endif
	ASSERT_EQ(::getsockname(listenSocket, reinterpret_cast<sockaddr*>(&bound), &boundLength), 0);
	const unsigned short port = ntohs(bound.sin_port);

	const std::string config =
		std::string(R"({"name":"RabbitmqPlugin","host":"127.0.0.1","port":)") +
		std::to_string(port) +
		R"(,"queue":"gg","user":"guest","password":"guest","vhost":"/","reconnect":true,"reconnectDelayMs":200})";

	Graftcode::Plugins::Rabbitmq::RabbitMqServer server;
	server.configure(config.c_str(), IgnoreMessage);

	std::exception_ptr failure;
	std::thread worker([&] {
		try {
			server.start();
		}
		catch (...) {
			failure = std::current_exception();
		}
	});
	struct StopWorker {
		Graftcode::Plugins::Rabbitmq::RabbitMqServer& server;
		std::thread& worker;
		~StopWorker() {
			server.stop();
			if (worker.joinable()) {
				worker.join();
			}
		}
	} stopWorker{ server, worker };

	ASSERT_TRUE(WaitForAccept(listenSocket, 5000)) << "consumer did not connect";
	const TestSocket first = ::accept(listenSocket, nullptr, nullptr);
	ASSERT_NE(first, kInvalidTestSocket);
	ResetPeer(first);

	ASSERT_TRUE(WaitForAccept(listenSocket, 5000)) << "consumer did not reconnect after the broker reset the socket";
	const TestSocket second = ::accept(listenSocket, nullptr, nullptr);
	ASSERT_NE(second, kInvalidTestSocket);
	CloseTestSocket(second);

	server.stop();
	worker.join();
	if (failure) {
		try {
			std::rethrow_exception(failure);
		}
		catch (const std::exception& error) {
			FAIL() << error.what();
		}
		catch (...) {
			FAIL() << "consumer thread exited with an unknown exception";
		}
	}
}

TEST(RabbitMqConfig, ReadsOneWayFlag) {
	Graftcode::Plugins::Rabbitmq::RabbitMqClientConfig enabled;
	Graftcode::Plugins::Rabbitmq::RabbitMqClient::ApplyConfigSource(
		R"({"host":"127.0.0.1","port":5672,"queue":"gg","oneWay":true})",
		enabled);
	EXPECT_TRUE(enabled.oneWay);

	Graftcode::Plugins::Rabbitmq::RabbitMqClientConfig disabled;
	Graftcode::Plugins::Rabbitmq::RabbitMqClient::ApplyConfigSource(
		R"({"host":"127.0.0.1","port":5672,"queue":"gg","oneWay":false})",
		disabled);
	EXPECT_FALSE(disabled.oneWay);

	Graftcode::Plugins::Rabbitmq::RabbitMqClientConfig omitted;
	Graftcode::Plugins::Rabbitmq::RabbitMqClient::ApplyConfigSource(
		R"({"host":"127.0.0.1","port":5672,"queue":"gg"})",
		omitted);
	EXPECT_FALSE(omitted.oneWay);
}

TEST(RabbitMqConfig, RejectsNonBooleanOneWay) {
	Graftcode::Plugins::Rabbitmq::RabbitMqClientConfig config;
	EXPECT_THROW(
		Graftcode::Plugins::Rabbitmq::RabbitMqClient::ApplyConfigSource(
			R"({"host":"127.0.0.1","port":5672,"queue":"gg","user":"guest","oneWay":"yes"})",
			config),
		std::runtime_error);
}

TEST(RabbitMqServerConfig, AcceptsBooleanOneWay) {
	Graftcode::Plugins::Rabbitmq::RabbitMqServer server;
	EXPECT_NO_THROW(server.configure(
		R"({"name":"RabbitmqPlugin","host":"127.0.0.1","port":5672,"queue":"gg","user":"guest","oneWay":true})",
		IgnoreMessage));
	EXPECT_NO_THROW(server.configure(
		R"({"name":"RabbitmqPlugin","host":"127.0.0.1","port":5672,"queue":"gg","user":"guest","oneWay":false})",
		IgnoreMessage));
}

TEST(RabbitMqServerConfig, RejectsNonBooleanOneWay) {
	Graftcode::Plugins::Rabbitmq::RabbitMqServer server;
	EXPECT_THROW(
		server.configure(
			R"({"name":"RabbitmqPlugin","host":"127.0.0.1","port":5672,"queue":"gg","user":"guest","oneWay":"yes"})",
			IgnoreMessage),
		std::runtime_error);
}

TEST(RabbitMqTransport, OneWayDoesNotWait) {
	if (std::getenv("RABBITMQ_LIVE") == nullptr) {
		GTEST_SKIP() << "RABBITMQ_LIVE is not set; broker round-trip is opt-in";
	}

	g_oneWaySeen.store(false);
	{
		std::lock_guard<std::mutex> lock(g_oneWayMutex);
		g_oneWayPayload.clear();
	}

	const char* serverConfig = R"({
		"name": "RabbitmqPlugin",
		"host": "127.0.0.1",
		"port": 5672,
		"queue": "graft.oneway.test",
		"user": "guest",
		"password": "guest",
		"vhost": "/",
		"oneWay": true
	})";
	const char* clientConfig = R"({
		"host": "127.0.0.1",
		"port": 5672,
		"queue": "graft.oneway.test",
		"user": "guest",
		"password": "guest",
		"vhost": "/",
		"rpcTimeoutMs": 5000,
		"oneWay": true
	})";

	Graftcode::Plugins::Rabbitmq::RabbitMqServer server;
	server.configure(serverConfig, RecordOneWay);

	std::exception_ptr failure;
	std::thread worker([&] {
		try {
			server.start();
		}
		catch (...) {
			failure = std::current_exception();
		}
	});
	struct StopWorker {
		Graftcode::Plugins::Rabbitmq::RabbitMqServer& server;
		std::thread& worker;
		~StopWorker() {
			server.stop();
			if (worker.joinable()) {
				worker.join();
			}
		}
	} stopWorker{ server, worker };

	std::this_thread::sleep_for(std::chrono::milliseconds(500));

	Graftcode::Plugins::Rabbitmq::RabbitMqClientConfig config;
	Graftcode::Plugins::Rabbitmq::RabbitMqClient::ApplyConfigSource(clientConfig, config);
	Graftcode::Plugins::Rabbitmq::RabbitMqRpcClient client(config);

	const auto started = std::chrono::steady_clock::now();
	const std::vector<byte> response = client.Call(kSamplePayload.data(), kSamplePayload.size());
	const auto elapsed = std::chrono::steady_clock::now() - started;

	EXPECT_TRUE(response.empty());
	EXPECT_LT(elapsed, std::chrono::seconds(2));

	for (int attempt = 0; attempt < 50 && !g_oneWaySeen.load(); ++attempt) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	EXPECT_TRUE(g_oneWaySeen.load());
	{
		std::lock_guard<std::mutex> lock(g_oneWayMutex);
		EXPECT_EQ(g_oneWayPayload, kSamplePayload);
	}

	server.stop();
	worker.join();
	if (failure) {
		try {
			std::rethrow_exception(failure);
		}
		catch (const std::exception& error) {
			FAIL() << error.what();
		}
		catch (...) {
			FAIL() << "consumer thread exited with an unknown exception";
		}
	}
}

