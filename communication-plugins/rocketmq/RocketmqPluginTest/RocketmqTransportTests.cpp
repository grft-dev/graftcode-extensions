#include <gtest/gtest.h>

#include "RocketmqConfig.h"
#include "RocketmqServer.h"
#include "TransportRocketmq.h"
#include "TransportPluginAbi.h"

#include <chrono>
#include <cstdlib>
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
extern "C" GraftcodeGateway::IServer* CreateServer();
extern "C" void DestroyServer(GraftcodeGateway::IServer* server);

namespace
{
	using Graftcode::Plugins::Rocketmq::ParseRocketmqConfig;
	using Graftcode::Plugins::Rocketmq::RocketmqServer;
	using Graftcode::Plugins::Rocketmq::TransportRocketmq;

	bool EchoProcess(
		const byte* requestData,
		std::size_t requestSize,
		GraftcodeGateway::IServer::WriteResponseFn writeResponse,
		void* writeContext)
	{
		if (writeResponse != nullptr) {
			writeResponse(writeContext, requestData, requestSize);
		}
		return true;
	}
}

TEST(RocketmqConfig, DefaultsAndAliases)
{
	const auto defaults = ParseRocketmqConfig("");
	EXPECT_EQ(defaults.endpoint, "127.0.0.1:8081");
	EXPECT_EQ(defaults.requestTopic, "graft-requests");
	EXPECT_EQ(defaults.replyTopic, "graft-replies");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);
	EXPECT_FALSE(defaults.tls);

	const auto parsed = ParseRocketmqConfig(R"({
		"endpoint": "10.0.0.8:8081",
		"queue": "graft-requests-netcore",
		"replyQueue": "graft-replies-netcore",
		"rpcTimeoutMs": 15000,
		"tls": true
	})");
	EXPECT_EQ(parsed.endpoint, "10.0.0.8:8081");
	EXPECT_TRUE(parsed.endpointFromJson);
	EXPECT_EQ(parsed.requestTopic, "graft-requests-netcore");
	EXPECT_EQ(parsed.replyTopic, "graft-replies-netcore");
	EXPECT_EQ(parsed.rpcTimeoutMs, 15000u);
	EXPECT_TRUE(parsed.tls);
}

TEST(RocketmqServer, ConfigureDoesNotOpenGrpcChannel)
{
	RocketmqServer server;
	server.configure(R"({"endpoint":"127.0.0.1:8081","requestTopic":"graft-requests"})", EchoProcess);
	EXPECT_FALSE(server.grpcChannelOpen());
	server.stop();
	EXPECT_FALSE(server.grpcChannelOpen());
}

TEST(RocketmqTransport, RejectsInvalidPayloadBeforeConnect)
{
	TransportRocketmq transport("", 0, R"({"endpoint":"127.0.0.1:8081"})");
	try {
		transport.SendCommand(nullptr, 4);
		FAIL() << "SendCommand should reject a null payload before connecting";
	}
	catch (const std::runtime_error& error) {
		EXPECT_STREQ(error.what(), "invalid RocketMQ payload");
	}
}

TEST(RocketmqAbi, CreateTransportDoesNotRequireTheProxy)
{
	char* error = nullptr;
	TransportPluginChannel* channel = CreateTransport("127.0.0.1", 8081, R"({"requestTopic":"graft-requests"})", &error);
	ASSERT_NE(channel, nullptr);
	if (error != nullptr) {
		TransportFreeBuffer(error);
	}
	DestroyTransport(channel);

	GraftcodeGateway::IServer* server = CreateServer();
	ASSERT_NE(server, nullptr);
	server->configure(R"({"name":"RocketmqPlugin"})", nullptr);
	EXPECT_FALSE(static_cast<RocketmqServer*>(server)->grpcChannelOpen());
	DestroyServer(server);
}

TEST(RocketmqLive, EchoOneSendCommand)
{
	const char* live = std::getenv("ROCKETMQ_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "ROCKETMQ_LIVE is not set; proxy round-trip is opt-in";
	}

	const char* config = R"({
		"endpoint": "127.0.0.1:8081",
		"requestTopic": "graft-requests",
		"replyTopic": "graft-replies",
		"rpcTimeoutMs": 30000
	})";

	GraftcodeGateway::IServer* server = CreateServer();
	ASSERT_NE(server, nullptr);
	server->configure(config, EchoProcess);
	server->start();

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
	while (!static_cast<RocketmqServer*>(server)->grpcChannelOpen()) {
		if (std::chrono::steady_clock::now() >= deadline) {
			server->stop();
			DestroyServer(server);
			FAIL() << "gateway did not open a gRPC channel to 127.0.0.1:8081";
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}

	char* error = nullptr;
	TransportPluginChannel* channel = CreateTransport(nullptr, 0, config, &error);
	ASSERT_NE(channel, nullptr) << (error != nullptr ? error : "CreateTransport failed");
	if (error != nullptr) {
		TransportFreeBuffer(error);
	}

	const unsigned char request[] = { 1, 2, 3, 4 };
	unsigned char* response = nullptr;
	int32_t responseLen = 0;
	const int32_t status = TransportSendCommand(channel, request, 4, &response, &responseLen);
	EXPECT_EQ(status, TRANSPORT_PLUGIN_OK);
	ASSERT_NE(response, nullptr);
	ASSERT_EQ(responseLen, 4);
	EXPECT_EQ(response[0], 1);
	EXPECT_EQ(response[1], 2);
	EXPECT_EQ(response[2], 3);
	EXPECT_EQ(response[3], 4);
	TransportFreeBuffer(response);
	DestroyTransport(channel);
	server->stop();
	DestroyServer(server);
}
