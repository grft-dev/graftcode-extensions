#include <gtest/gtest.h>

#include "NsqHttpGet.h"
#include "NsqServer.h"
#include "TransportNsq.h"
#include "TransportPluginAbi.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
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

namespace {
	using Graftcode::Plugins::Nsq::ApplyConfigSource;
	using Graftcode::Plugins::Nsq::BuildFinishCommand;
	using Graftcode::Plugins::Nsq::BuildMessageFrame;
	using Graftcode::Plugins::Nsq::BuildNopCommand;
	using Graftcode::Plugins::Nsq::BuildPubCommand;
	using Graftcode::Plugins::Nsq::BuildReadyCommand;
	using Graftcode::Plugins::Nsq::BuildSubscribeCommand;
	using Graftcode::Plugins::Nsq::DecodeMessageBody;
	using Graftcode::Plugins::Nsq::EncodeMessageBody;
	using Graftcode::Plugins::Nsq::IsPluginName;
	using Graftcode::Plugins::Nsq::MakeReplyTopic;
	using Graftcode::Plugins::Nsq::MessageEnvelope;
	using Graftcode::Plugins::Nsq::NopSilenceMs;
	using Graftcode::Plugins::Nsq::NsqClientConfig;
	using Graftcode::Plugins::Nsq::NsqFrame;
	using Graftcode::Plugins::Nsq::NsqServer;
	using Graftcode::Plugins::Nsq::ParseNsqMessage;
	using Graftcode::Plugins::Nsq::ProtocolMagic;
	using Graftcode::Plugins::Nsq::TransportNsq;
	using Graftcode::Plugins::Nsq::TryParseFrame;
	using Graftcode::Plugins::Nsq::ValidateNsqName;

	bool EchoProcess(const byte* requestData, std::size_t requestSize, GraftcodeGateway::IServer::WriteResponseFn writeResponse, void* writeContext)
	{
		if (writeResponse != nullptr) {
			writeResponse(writeContext, requestData, requestSize);
		}
		return true;
	}

	bool AcceptProcess(const byte*, std::size_t, GraftcodeGateway::IServer::WriteResponseFn, void*)
	{
		return true;
	}

	bool RequestWasFinished(const std::string& topic)
	{
		const nlohmann::json stats = nlohmann::json::parse(NsqHttpGet("127.0.0.1", 4151, "/stats?format=json"));
		if (!stats.contains("topics") || !stats["topics"].is_array()) {
			return false;
		}
		for (const auto& topicNode : stats["topics"]) {
			if (!topicNode.contains("topic_name") || topicNode["topic_name"].get<std::string>() != topic) {
				continue;
			}
			if (!topicNode.contains("channels") || !topicNode["channels"].is_array()) {
				return false;
			}
			for (const auto& channel : topicNode["channels"]) {
				if (!channel.contains("channel_name") || channel["channel_name"].get<std::string>() != "gg") {
					continue;
				}
				const auto value = [](const nlohmann::json& node, const char* key) {
					return node.contains(key) && node[key].is_number() ? node[key].get<std::int64_t>() : static_cast<std::int64_t>(-1);
				};
				return value(channel, "depth") == 0
					&& value(channel, "in_flight_count") == 0
					&& value(channel, "timeout_count") == 0
					&& value(channel, "requeue_count") == 0
					&& value(channel, "message_count") >= 1;
			}
		}
		return false;
	}
}

TEST(NsqTransport, SendCommandRejectsInvalidPayloadArguments) {
	TransportNsq transport("127.0.0.1", 4150, R"({"name":"NsqPlugin","requestTopic":"graft_requests"})");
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
			EXPECT_STREQ(error.what(), "invalid NSQ payload");
		}
	}
}

TEST(NsqMessageBody, RoundTripsNewlinesAndZeros) {
	MessageEnvelope envelope;
	envelope.correlationId = "abc123";
	envelope.replyTopic = "graft_replies_instance";
	envelope.payload = { 'a', '\n', '\0', 'b', '\r', '\n', 'c' };

	const std::vector<byte> encoded = EncodeMessageBody(envelope);
	const MessageEnvelope decoded = DecodeMessageBody(encoded.data(), encoded.size());
	EXPECT_EQ(decoded.correlationId, envelope.correlationId);
	EXPECT_EQ(decoded.replyTopic, envelope.replyTopic);
	EXPECT_EQ(decoded.payload, envelope.payload);
}

TEST(NsqMessageBody, RejectsMissingHeaderAndDottedTopic) {
	const byte payload[] = { 'n', 'o', '-', 'h', 'e', 'a', 'd', 'e', 'r' };
	EXPECT_THROW(DecodeMessageBody(payload, sizeof(payload)), std::runtime_error);

	MessageEnvelope dotted;
	dotted.correlationId = "abc";
	dotted.replyTopic = "graft.replies";
	EXPECT_THROW(EncodeMessageBody(dotted), std::runtime_error);
	EXPECT_THROW(ValidateNsqName("graft.requests", "topic"), std::runtime_error);
	EXPECT_THROW(ValidateNsqName("", "topic"), std::runtime_error);
	EXPECT_THROW(ValidateNsqName(std::string(65, 'a'), "topic"), std::runtime_error);
	EXPECT_NO_THROW(ValidateNsqName(std::string(64, 'a'), "topic"));
}

TEST(NsqProtocol, MagicCommandsAndMessageFrame) {
	const std::vector<byte> magic = ProtocolMagic();
	ASSERT_EQ(magic.size(), 4u);
	EXPECT_EQ(magic[0], static_cast<byte>(' '));
	EXPECT_EQ(magic[1], static_cast<byte>(' '));
	EXPECT_EQ(magic[2], static_cast<byte>('V'));
	EXPECT_EQ(magic[3], static_cast<byte>('2'));

	EXPECT_EQ(BuildSubscribeCommand("graft_requests", "gg"), "SUB graft_requests gg\n");
	EXPECT_EQ(BuildReadyCommand(1), "RDY 1\n");
	EXPECT_EQ(BuildFinishCommand("0123456789abcdef"), "FIN 0123456789abcdef\n");
	EXPECT_EQ(BuildNopCommand(), "NOP\n");
	EXPECT_THROW(BuildSubscribeCommand("graft.requests", "gg"), std::runtime_error);

	const std::vector<byte> body{ 0x10, 0x00, 0xff };
	const std::vector<byte> pub = BuildPubCommand("graft_requests", body);
	const std::string prefix = "PUB graft_requests\n";
	ASSERT_GE(pub.size(), prefix.size() + 4 + body.size());
	EXPECT_EQ(std::string(pub.begin(), pub.begin() + static_cast<std::ptrdiff_t>(prefix.size())), prefix);
	EXPECT_EQ(pub[prefix.size()], 0);
	EXPECT_EQ(pub[prefix.size() + 1], 0);
	EXPECT_EQ(pub[prefix.size() + 2], 0);
	EXPECT_EQ(pub[prefix.size() + 3], 3);
	EXPECT_EQ(pub.back(), static_cast<byte>(0xff));

	const std::vector<byte> frame = BuildMessageFrame("0123456789abcdef", body);
	NsqFrame parsed;
	EXPECT_EQ(TryParseFrame(frame.data(), 3, parsed), 0u);
	const std::size_t consumed = TryParseFrame(frame.data(), frame.size(), parsed);
	EXPECT_EQ(consumed, frame.size());
	const auto message = ParseNsqMessage(parsed.data.data(), parsed.data.size());
	EXPECT_EQ(message.id, "0123456789abcdef");
	EXPECT_EQ(message.body, body);
}

TEST(NsqTimeout, NopFiresAfterHalfTheRpcTimeout) {
	EXPECT_EQ(NopSilenceMs(30000), 15000u);
	EXPECT_EQ(NopSilenceMs(1), 1u);
	EXPECT_EQ(NopSilenceMs(2), 1u);
	EXPECT_EQ(NopSilenceMs(0), 15000u);
}

TEST(NsqReplyTopic, UsesUnderscoresAndNoDots) {
	const std::string first = MakeReplyTopic();
	const std::string second = MakeReplyTopic();
	EXPECT_EQ(first.rfind("graft_replies_", 0), 0u);
	EXPECT_EQ(first.find('.'), std::string::npos);
	EXPECT_NE(first, second);
	EXPECT_LE(first.size(), 64u);
	EXPECT_NO_THROW(ValidateNsqName(first, "topic"));
}

TEST(NsqConfig, AppliesDefaultsAliasesAndWrappedPlugin) {
	NsqClientConfig defaults;
	ApplyConfigSource("", defaults);
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 4150);
	EXPECT_EQ(defaults.requestTopic, "graft_requests");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);
	EXPECT_TRUE(IsPluginName("NsqPlugin"));
	EXPECT_TRUE(IsPluginName("libNsqPlugin"));
	EXPECT_FALSE(IsPluginName("OtherPlugin"));

	NsqClientConfig fromQueue;
	ApplyConfigSource(R"({"queue":"from_queue","rpcTimeoutMs":1500})", fromQueue);
	EXPECT_EQ(fromQueue.requestTopic, "from_queue");
	EXPECT_EQ(fromQueue.rpcTimeoutMs, 1500u);

	NsqClientConfig topicWins;
	ApplyConfigSource(R"({"requestTopic":"primary","queue":"ignored"})", topicWins);
	EXPECT_EQ(topicWins.requestTopic, "primary");

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "NsqPlugin",
					"host": "broker.internal",
					"port": 4155,
					"requestTopic": "graft_requests_netcore"
				}
			}
		}
	})";
	NsqClientConfig nested;
	ApplyConfigSource(wrapped, nested);
	EXPECT_EQ(nested.name, "NsqPlugin");
	EXPECT_EQ(nested.host, "broker.internal");
	EXPECT_EQ(nested.port, 4155);
	EXPECT_EQ(nested.requestTopic, "graft_requests_netcore");

	const auto path = std::filesystem::temp_directory_path() / "nsq-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"libNsqPlugin","host":"files.example","port":4156,"queue":"file_topic"})";
	}
	NsqClientConfig fromFile;
	ApplyConfigSource(path.string(), fromFile);
	EXPECT_EQ(fromFile.name, "libNsqPlugin");
	EXPECT_EQ(fromFile.host, "files.example");
	EXPECT_EQ(fromFile.port, 4156);
	EXPECT_EQ(fromFile.requestTopic, "file_topic");
	std::filesystem::remove(path);
}

TEST(NsqServer, ConfigureValidatesNameWithoutConnecting) {
	NsqServer server;
	EXPECT_THROW(server.configure("{}", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"NsqPlugin"})", nullptr), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"NsqPlugin","requestTopic":"graft.requests"})", AcceptProcess), std::runtime_error);
	EXPECT_NO_THROW(server.configure(R"({"name":"NsqPlugin"})", AcceptProcess));
	EXPECT_NO_THROW(server.configure(R"({"name":"libNsqPlugin","queue":"graft_requests"})", AcceptProcess));
	EXPECT_NO_THROW(server.configure(R"({"name"="NsqPlugin"})", AcceptProcess));
	EXPECT_FALSE(server.IsReady());
}

TEST(NsqAbi, ExportsRejectBadInputWithoutConnecting) {
	char* error = nullptr;
	TransportPluginChannel* rejected = CreateTransport("127.0.0.1", 4150, R"({"name":"OtherPlugin"})", &error);
	EXPECT_EQ(rejected, nullptr);
	ASSERT_NE(error, nullptr);
	TransportFreeBuffer(error);

	error = nullptr;
	TransportPluginChannel* channel = CreateTransport(
		"127.0.0.1",
		1,
		R"({"name":"NsqPlugin","requestTopic":"graft_requests"})",
		&error);
	ASSERT_NE(channel, nullptr);
	EXPECT_EQ(error, nullptr);
	unsigned char* response = nullptr;
	int32_t responseLen = 0;
	EXPECT_EQ(TransportSendCommand(nullptr, nullptr, 0, &response, &responseLen), TRANSPORT_PLUGIN_ERROR);
	DestroyTransport(channel);

	GraftcodeGateway::IServer* server = CreateServer();
	ASSERT_NE(server, nullptr);
	EXPECT_THROW(server->configure("{}", AcceptProcess), std::runtime_error);
	DestroyServer(server);
}

TEST(NsqTransport, ClosedPortFailsFast) {
	TransportNsq transport("127.0.0.1", 1, R"({"name":"NsqPlugin","requestTopic":"graft_requests","rpcTimeoutMs":1000})");
	byte payload = 0x2a;
	EXPECT_THROW(transport.SendCommand(&payload, 1), std::runtime_error);
}

TEST(NsqTransport, LiveEchoFinishesRequest) {
	const char* live = std::getenv("NSQ_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "NSQ_LIVE is not set; broker round-trip is opt-in";
	}

	std::ostringstream topicStream;
	topicStream << "graft_requests_live_" << std::hex
		<< static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count());
	const std::string topic = topicStream.str();
	const std::string config = std::string(R"({"name":"NsqPlugin","host":"127.0.0.1","port":4150,"rpcTimeoutMs":30000,"requestTopic":")")
		+ topic + "\"}";

	NsqServer server;
	ASSERT_NO_THROW(server.configure(config.c_str(), EchoProcess));
	std::thread serverThread([&server] { server.start(); });
	struct JoinServer {
		NsqServer& server;
		std::thread& thread;
		~JoinServer() {
			server.stop();
			if (thread.joinable()) {
				thread.join();
			}
		}
	} joinServer{ server, serverThread };

	for (int attempt = 0; attempt < 50 && !server.IsReady(); ++attempt) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	ASSERT_TRUE(server.IsReady());

	const std::vector<byte> payload{ 'e', 'c', 'h', 'o', '\n', '\0', '!' };
	std::vector<byte> actual;
	{
		TransportNsq transport("127.0.0.1", 4150, config);
		actual = transport.SendCommand(const_cast<byte*>(payload.data()), static_cast<int32_t>(payload.size()));
	}
	EXPECT_EQ(actual, payload);

	bool finished = false;
	for (int attempt = 0; attempt < 50; ++attempt) {
		try {
			if (RequestWasFinished(topic)) {
				finished = true;
				break;
			}
		}
		catch (const std::exception&) {
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	EXPECT_TRUE(finished);
}
