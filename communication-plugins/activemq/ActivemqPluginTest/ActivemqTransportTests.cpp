#include <gtest/gtest.h>

#include "ActivemqClient.h"
#include "ActivemqServer.h"
#include "TransportActivemq.h"
#include "TransportPluginAbi.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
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
extern "C" void TransportFreeBuffer(void* buffer);
extern "C" GraftcodeGateway::IServer* CreateServer();
extern "C" void DestroyServer(GraftcodeGateway::IServer* server);

namespace
{
	using Graftcode::Plugins::Activemq::ActivemqClient;
	using Graftcode::Plugins::Activemq::ActivemqClientConfig;
	using Graftcode::Plugins::Activemq::ActivemqServer;
	using Graftcode::Plugins::Activemq::DecodeStomp;
	using Graftcode::Plugins::Activemq::StompDecodeKind;
	using Graftcode::Plugins::Activemq::StompDestination;
	using Graftcode::Plugins::Activemq::StompFrame;
	using Graftcode::Plugins::Activemq::TransportActivemq;

	bool EchoProcess(
		const GraftcodeGateway::IServer::byte* requestData,
		std::size_t requestSize,
		GraftcodeGateway::IServer::WriteResponseFn writeResponse,
		void* writeContext)
	{
		if (writeResponse != nullptr) {
			writeResponse(writeContext, requestData, requestSize);
		}
		return true;
	}

	std::vector<unsigned char> RoundTrip(const StompFrame& frame)
	{
		const std::vector<unsigned char> encoded = frame.Encode();
		const auto decoded = DecodeStomp(encoded.data(), encoded.size());
		EXPECT_EQ(decoded.kind, StompDecodeKind::Frame);
		EXPECT_EQ(decoded.consumed, encoded.size());
		return decoded.frame.body;
	}
}

TEST(ActivemqStomp, BodyWithNullBytesRoundTripsViaContentLength)
{
	StompFrame frame;
	frame.command = "SEND";
	frame.SetHeader("destination", "/queue/graft.requests");
	frame.SetHeader("correlation-id", "abc");
	frame.body = { 0x00, 0x01, 0xff, 0x00, 'A' };
	frame.SetHeader("content-length", std::to_string(frame.body.size()));

	const std::vector<unsigned char> encoded = frame.Encode();
	ASSERT_EQ(encoded.back(), 0);
	const auto decoded = DecodeStomp(encoded.data(), encoded.size());
	ASSERT_EQ(decoded.kind, StompDecodeKind::Frame);
	EXPECT_EQ(decoded.frame.command, "SEND");
	EXPECT_EQ(decoded.frame.HeaderOrEmpty("destination"), "/queue/graft.requests");
	EXPECT_EQ(decoded.frame.HeaderOrEmpty("correlation-id"), "abc");
	EXPECT_EQ(decoded.frame.body, frame.body);
	EXPECT_EQ(RoundTrip(frame), frame.body);
}

TEST(ActivemqStomp, HeartbeatThenTwoFrames)
{
	StompFrame first;
	first.command = "MESSAGE";
	first.SetHeader("correlation-id", "one");
	first.body = { 'x' };
	first.SetHeader("content-length", "1");

	StompFrame second;
	second.command = "MESSAGE";
	second.SetHeader("correlation-id", "two");
	second.body = { 0x00, 0x02 };
	second.SetHeader("content-length", "2");

	std::vector<unsigned char> buffer;
	buffer.push_back('\n');
	const auto firstBytes = first.Encode();
	const auto secondBytes = second.Encode();
	buffer.insert(buffer.end(), firstBytes.begin(), firstBytes.end());
	buffer.push_back('\n');
	buffer.insert(buffer.end(), secondBytes.begin(), secondBytes.end());

	auto heartbeat = DecodeStomp(buffer.data(), buffer.size());
	ASSERT_EQ(heartbeat.kind, StompDecodeKind::Heartbeat);
	buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(heartbeat.consumed));

	auto decodedFirst = DecodeStomp(buffer.data(), buffer.size());
	ASSERT_EQ(decodedFirst.kind, StompDecodeKind::Frame);
	EXPECT_EQ(decodedFirst.frame.body, first.body);
	buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(decodedFirst.consumed));

	auto between = DecodeStomp(buffer.data(), buffer.size());
	ASSERT_EQ(between.kind, StompDecodeKind::Heartbeat);
	buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(between.consumed));

	auto decodedSecond = DecodeStomp(buffer.data(), buffer.size());
	ASSERT_EQ(decodedSecond.kind, StompDecodeKind::Frame);
	EXPECT_EQ(decodedSecond.frame.body, second.body);
	EXPECT_EQ(decodedSecond.consumed, buffer.size());
}

TEST(ActivemqStomp, IncompleteFrameNeedsMoreBytes)
{
	const unsigned char partial[] = { 'C', 'O', 'N', 'N', 'E', 'C', 'T', '\n' };
	const auto decoded = DecodeStomp(partial, sizeof(partial));
	EXPECT_EQ(decoded.kind, StompDecodeKind::NeedMore);
	EXPECT_EQ(decoded.consumed, 0u);
}

TEST(ActivemqStomp, HeaderEscapeRoundTrip)
{
	const std::string raw = "a:b\\c\nd\re";
	EXPECT_EQ(StompFrame::Unescape(StompFrame::Escape(raw)), raw);

	StompFrame frame;
	frame.command = "SEND";
	frame.SetHeader("correlation-id", raw);
	frame.SetHeader("content-length", "0");
	const auto encoded = frame.Encode();
	const auto decoded = DecodeStomp(encoded.data(), encoded.size());
	ASSERT_EQ(decoded.kind, StompDecodeKind::Frame);
	EXPECT_EQ(decoded.frame.HeaderOrEmpty("correlation-id"), raw);
}

TEST(ActivemqStomp, DestinationPrefix)
{
	EXPECT_EQ(StompDestination("graft.requests"), "/queue/graft.requests");
	EXPECT_EQ(StompDestination("/queue/graft.requests"), "/queue/graft.requests");
	EXPECT_EQ(StompDestination(""), "/queue/graft.requests");
}

TEST(ActivemqConfig, DefaultsAndNestedOverride)
{
	const auto defaults = ActivemqClient::ParseServerConfig("{}");
	EXPECT_EQ(defaults.name, "ActivemqPlugin");
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 61613);
	EXPECT_EQ(defaults.queue, "graft.requests");
	EXPECT_EQ(defaults.user, "admin");
	EXPECT_EQ(defaults.password, "admin");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);

	EXPECT_THROW(ActivemqClient::ParseServerConfig(""), std::runtime_error);
	EXPECT_THROW(ActivemqClient::ParseServerConfig(R"({"port":0})"), std::runtime_error);
	EXPECT_THROW(ActivemqClient::ParseServerConfig("not-json"), std::runtime_error);

	ActivemqClientConfig config;
	ActivemqClient::ApplyConfigSource(
		R"({"configurations":{"graft.nuget.netapp":{"plugin":{"queue":"graft.requests.netcore","port":61613}}}})",
		config);
	EXPECT_EQ(config.queue, "graft.requests.netcore");
	EXPECT_EQ(config.port, 61613);
	EXPECT_EQ(config.host, "localhost");
	EXPECT_EQ(config.user, "admin");
}

TEST(ActivemqSmoke, ConfigureAndCreateTransportDoNotConnect)
{
	ActivemqServer server;
	server.configure("{}", EchoProcess);
	server.stop();

	GraftcodeGateway::IServer* created = CreateServer();
	ASSERT_NE(created, nullptr);
	created->configure(
		R"({"name":"ActivemqPlugin","host":"127.0.0.1","port":1,"queue":"graft.smoke"})",
		EchoProcess);
	DestroyServer(created);

	char* errorMessage = nullptr;
	TransportPluginChannel* channel = CreateTransport(
		"127.0.0.1",
		1,
		R"({"host":"127.0.0.1","port":1,"queue":"graft.smoke"})",
		&errorMessage);
	ASSERT_NE(channel, nullptr) << (errorMessage != nullptr ? errorMessage : "");
	DestroyTransport(channel);
	TransportFreeBuffer(errorMessage);
}

TEST(ActivemqSmoke, SendCommandRejectsInvalidPayload)
{
	TransportActivemq transport("127.0.0.1", 1, R"({"host":"127.0.0.1","port":1,"queue":"graft.smoke"})");
	byte sample = 0x01;
	for (const auto& args : { std::pair<byte*, int32_t>{ nullptr, -1 },
			std::pair<byte*, int32_t>{ nullptr, 0 },
			std::pair<byte*, int32_t>{ nullptr, 8 },
			std::pair<byte*, int32_t>{ &sample, -5 } }) {
		try {
			transport.SendCommand(args.first, args.second);
			FAIL() << "SendCommand should reject invalid payload arguments";
		}
		catch (const std::runtime_error& error) {
			EXPECT_STREQ(error.what(), "invalid ActiveMQ payload");
		}
	}
}

TEST(ActivemqLive, EchoOneSendCommand)
{
	const char* live = std::getenv("ACTIVEMQ_LIVE");
	if (live == nullptr || live[0] == '\0' || std::strcmp(live, "0") == 0) {
		GTEST_SKIP() << "ACTIVEMQ_LIVE is not set; broker round-trip is opt-in";
	}

	const char* config =
		R"({"name":"ActivemqPlugin","host":"127.0.0.1","port":61613,"queue":"graft.activemq.live","user":"admin","password":"admin","rpcTimeoutMs":15000})";

	ActivemqServer server;
	server.configure(config, EchoProcess);
	std::thread serverThread([&server] {
		try {
			server.start();
		}
		catch (const std::exception& ex) {
			std::cerr << ex.what() << std::endl;
		}
	});
	struct StopServer
	{
		ActivemqServer& server;
		std::thread& thread;
		~StopServer()
		{
			server.stop();
			if (thread.joinable()) {
				thread.join();
			}
		}
	} guard{ server, serverThread };

	ASSERT_TRUE(server.WaitUntilConsuming(std::chrono::seconds(15)))
		<< "broker at 127.0.0.1:61613 did not accept the STOMP consumer";

	TransportActivemq transport("127.0.0.1", 61613, config);
	const std::vector<byte> payload{ 0x00, 0x01, 0x02, 'A', 0x00 };
	const std::vector<byte> response = transport.SendCommand(
		const_cast<byte*>(payload.data()),
		static_cast<int32_t>(payload.size()));
	EXPECT_EQ(response, payload);
}
