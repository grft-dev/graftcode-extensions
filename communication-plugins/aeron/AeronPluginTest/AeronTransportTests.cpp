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

#include "AeronConfig.h"
#include "AeronFrame.h"
#include "AeronProbe.h"
#include "AeronServer.h"
#include "TransportAeron.h"

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
	using Graftcode::Plugins::Aeron::AeronFrame;
	using Graftcode::Plugins::Aeron::AeronServer;
	using Graftcode::Plugins::Aeron::EncodeFrame;
	using Graftcode::Plugins::Aeron::MediaDriverCloseCalls;
	using Graftcode::Plugins::Aeron::MediaDriverStartCalls;
	using Graftcode::Plugins::Aeron::TransportAeron;
	using Graftcode::Plugins::Aeron::TryDecodeFrame;

	bool EchoProcess(
		const byte* requestData,
		std::size_t requestSize,
		GraftcodeGateway::IServer::WriteResponseFn writeResponse,
		void* writeContext)
	{
		writeResponse(writeContext, requestData, requestSize);
		return true;
	}

	void ExpectInvalidPayload(TransportAeron& transport, byte* payload, int32_t length)
	{
		try {
			transport.SendCommand(payload, length);
			FAIL() << "SendCommand should reject invalid payload arguments";
		}
		catch (const std::runtime_error& error) {
			EXPECT_STREQ(error.what(), "invalid Aeron payload");
		}
	}

	class UdpPort
	{
	public:
		UdpPort()
		{
#ifdef _WIN32
			WSAData wsa{};
			if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
				throw std::runtime_error("WSAStartup failed");
			}
			startedWsa_ = true;
			socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			if (socket_ == INVALID_SOCKET) {
				throw std::runtime_error("socket failed");
			}
#else
			socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			if (socket_ < 0) {
				throw std::runtime_error("socket failed");
			}
#endif
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			address.sin_port = 0;
			if (::bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
				throw std::runtime_error("bind failed");
			}
			socklen_t length = sizeof(address);
			if (::getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
				throw std::runtime_error("getsockname failed");
			}
			port_ = ntohs(address.sin_port);
		}

		~UdpPort()
		{
#ifdef _WIN32
			if (socket_ != INVALID_SOCKET) {
				closesocket(socket_);
			}
			if (startedWsa_) {
				WSACleanup();
			}
#else
			if (socket_ >= 0) {
				::close(socket_);
			}
#endif
		}

		unsigned short Port() const { return port_; }

	private:
#ifdef _WIN32
		SOCKET socket_{ INVALID_SOCKET };
		bool startedWsa_{ false };
#else
		int socket_{ -1 };
#endif
		unsigned short port_{ 0 };
	};
}

TEST(AeronFrame, RoundTripIsLittleEndian)
{
	const std::uint8_t payload[] = { 0x10, 0x20, 0x30 };
	const std::vector<std::uint8_t> encoded = EncodeFrame("127.0.0.1:40124", "cid-1", payload, sizeof(payload));
	ASSERT_GE(encoded.size(), 4u);
	EXPECT_EQ(encoded[0], static_cast<std::uint8_t>(std::string("127.0.0.1:40124").size()));
	EXPECT_EQ(encoded[1], 0);

	AeronFrame decoded;
	ASSERT_TRUE(TryDecodeFrame(encoded.data(), encoded.size(), decoded));
	EXPECT_EQ(decoded.replyEndpoint, "127.0.0.1:40124");
	EXPECT_EQ(decoded.correlationId, "cid-1");
	ASSERT_EQ(decoded.payload.size(), sizeof(payload));
	EXPECT_EQ(decoded.payload[0], 0x10);
	EXPECT_EQ(decoded.payload[2], 0x30);

	const std::vector<std::uint8_t> reply = EncodeFrame("", "cid-1", payload, sizeof(payload));
	ASSERT_GE(reply.size(), 2u);
	EXPECT_EQ(reply[0], 0);
	EXPECT_EQ(reply[1], 0);
	AeronFrame replyFrame;
	ASSERT_TRUE(TryDecodeFrame(reply.data(), reply.size(), replyFrame));
	EXPECT_TRUE(replyFrame.replyEndpoint.empty());
	EXPECT_EQ(replyFrame.correlationId, "cid-1");
}

TEST(AeronFrame, TruncatedFrameIsRejected)
{
	const std::uint8_t truncated[] = { 0x02, 0x00, 'a' };
	AeronFrame frame;
	EXPECT_FALSE(TryDecodeFrame(truncated, sizeof(truncated), frame));
	EXPECT_FALSE(TryDecodeFrame(nullptr, 0, frame));
}

TEST(AeronTransport, SendCommandRejectsInvalidPayloadArguments)
{
	const int starts = MediaDriverStartCalls().load();
	TransportAeron transport(
		"127.0.0.1",
		40123,
		R"({"replyEndpoint":"127.0.0.1:40124","rpcTimeoutMs":30000})");

	byte sample = 0x01;
	ExpectInvalidPayload(transport, nullptr, -1);
	ExpectInvalidPayload(transport, nullptr, 0);
	ExpectInvalidPayload(transport, nullptr, 8);
	ExpectInvalidPayload(transport, &sample, -5);
	EXPECT_EQ(MediaDriverStartCalls().load(), starts);
}

TEST(AeronConfig, ReadsNestedPluginAndDefaultsTheName)
{
	Graftcode::Plugins::Aeron::AeronConfig config;
	Graftcode::Plugins::Aeron::ApplyClientConfig(
		R"({
			"name": "graft.nuget.netapp",
			"endpoint": "plugin|127.0.0.1:0",
			"configurations": {
				"graft.nuget.netapp": {
					"plugin": {
						"endpoint": "127.0.0.1:40123",
						"replyEndpoint": "127.0.0.1:40124"
					}
				}
			}
		})",
		"",
		0,
		config);
	EXPECT_EQ(config.name, "AeronPlugin");
	EXPECT_EQ(config.endpoint, "127.0.0.1:40123");
	EXPECT_EQ(config.replyEndpoint, "127.0.0.1:40124");

	AeronServer server;
	EXPECT_NO_THROW(server.configure("{}", EchoProcess));
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", EchoProcess), std::runtime_error);
}

TEST(AeronServer, ConfigureDoesNotStartMediaDriver)
{
	const int starts = MediaDriverStartCalls().load();
	const int closes = MediaDriverCloseCalls().load();
	AeronServer server;
	server.configure(
		R"({"name":"AeronPlugin","endpoint":"127.0.0.1:40123","requestStream":1001,"replyStream":1002})",
		EchoProcess);
	EXPECT_EQ(MediaDriverStartCalls().load(), starts);
	EXPECT_EQ(MediaDriverCloseCalls().load(), closes);
}

TEST(AeronTransport, LiveRoundTrip)
{
	if (std::getenv("AERON_LIVE") == nullptr) {
		GTEST_SKIP() << "AERON_LIVE is not set; media-driver round-trip is opt-in";
	}

	unsigned short request = 0;
	unsigned short reply = 0;
	{
		UdpPort requestPort;
		UdpPort replyPort;
		request = requestPort.Port();
		reply = replyPort.Port();
	}

	const int starts = MediaDriverStartCalls().load();
	const int closes = MediaDriverCloseCalls().load();
	const std::string endpoint = "127.0.0.1:" + std::to_string(request);
	const std::string replyEndpoint = "127.0.0.1:" + std::to_string(reply);
	const std::string serverConfig =
		std::string("{\"name\":\"AeronPlugin\",\"endpoint\":\"") + endpoint +
		"\",\"requestStream\":1001,\"replyStream\":1002,\"rpcTimeoutMs\":30000}";
	const std::string clientConfig =
		std::string("{\"replyEndpoint\":\"") + replyEndpoint +
		"\",\"requestStream\":1001,\"replyStream\":1002,\"rpcTimeoutMs\":30000}";

	AeronServer server;
	server.configure(serverConfig.c_str(), EchoProcess);

	std::exception_ptr serverError;
	std::thread serverThread([&] {
		try {
			server.start();
		}
		catch (...) {
			serverError = std::current_exception();
		}
	});

	try {
		TransportAeron transport("127.0.0.1", request, clientConfig);
		const byte payload[] = { 0x01, 0x02, 0x03, 0x04 };
		const std::vector<byte> response = transport.SendCommand(
			const_cast<byte*>(payload),
			static_cast<int32_t>(sizeof(payload)));
		ASSERT_EQ(response.size(), sizeof(payload));
		EXPECT_EQ(response[0], 0x01);
		EXPECT_EQ(response[1], 0x02);
		EXPECT_EQ(response[2], 0x03);
		EXPECT_EQ(response[3], 0x04);
	}
	catch (...) {
		server.stop();
		serverThread.join();
		throw;
	}

	server.stop();
	serverThread.join();
	if (serverError) {
		std::rethrow_exception(serverError);
	}
	EXPECT_GT(MediaDriverStartCalls().load(), starts);
	EXPECT_GT(MediaDriverCloseCalls().load(), closes);
}
