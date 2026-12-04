#include <gtest/gtest.h>

#include "TransportBull.h"
#include "BullServer.h"
#include "TransportPluginAbi.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

namespace {
	using Graftcode::Plugins::Bull::ApplyConfigSource;
	using Graftcode::Plugins::Bull::BlpopSecondsFromTimeout;
	using Graftcode::Plugins::Bull::BullClientConfig;
	using Graftcode::Plugins::Bull::BullEnvelope;
	using Graftcode::Plugins::Bull::BullServer;
	using Graftcode::Plugins::Bull::DecodeEnvelope;
	using Graftcode::Plugins::Bull::EncodeEnvelope;
	using Graftcode::Plugins::Bull::TransportBull;
	using Graftcode::Plugins::Bull::WaitListName;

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
}

TEST(BullTransport, SendCommandRejectsInvalidPayloadArguments) {
	TransportBull transport("127.0.0.1", 6379, R"({"name":"BullPlugin","requestQueue":"graft.requests"})");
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
			EXPECT_STREQ(error.what(), "invalid Bull payload");
		}
	}
}

TEST(BullTransport, CreateTransportRejectsUnknownNameWithoutConnecting) {
	char* error = nullptr;
	TransportPluginChannel* channel = CreateTransport("127.0.0.1", 6379, R"({"name":"OtherPlugin"})", &error);
	EXPECT_EQ(channel, nullptr);
	ASSERT_NE(error, nullptr);
	EXPECT_NE(std::string(error).find("Bull"), std::string::npos);
	TransportFreeBuffer(error);
}

TEST(BullTransport, CreateTransportDestroyLeavesRedisUntouched) {
	char* error = nullptr;
	TransportPluginChannel* channel = CreateTransport(
		"127.0.0.1",
		6379,
		R"({"name":"libBullPlugin","requestQueue":"graft.requests"})",
		&error);
	EXPECT_EQ(error, nullptr);
	ASSERT_NE(channel, nullptr);
	DestroyTransport(channel);
	TransportFreeBuffer(error);
}

TEST(BullEnvelope, RoundTripsNewlinesAndZeros) {
	BullEnvelope envelope;
	envelope.correlationId = "abc123";
	envelope.replyList = "bull:graft.replies.instance:wait";
	envelope.payload = { 'a', '\n', '\0', 'b', '\r', '\n', 'c' };

	const std::vector<byte> encoded = EncodeEnvelope(envelope);
	const BullEnvelope decoded = DecodeEnvelope(encoded.data(), encoded.size());
	EXPECT_EQ(decoded.correlationId, envelope.correlationId);
	EXPECT_EQ(decoded.replyList, envelope.replyList);
	EXPECT_EQ(decoded.payload, envelope.payload);
}

TEST(BullEnvelope, RejectsMissingHeader) {
	const byte payload[] = { 'n', 'o', '-', 'h', 'e', 'a', 'd', 'e', 'r' };
	EXPECT_THROW(DecodeEnvelope(payload, sizeof(payload)), std::runtime_error);
}

TEST(BullList, UsesBullWaitListNames) {
	EXPECT_EQ(WaitListName("graft.requests"), "bull:graft.requests:wait");
	EXPECT_EQ(WaitListName("graft.requests.netcore"), "bull:graft.requests.netcore:wait");
	EXPECT_EQ(WaitListName("graft.requests.python"), "bull:graft.requests.python:wait");
	EXPECT_THROW(WaitListName(""), std::runtime_error);
}

TEST(BullTimeout, BlpopTruncatesToWholeSeconds) {
	EXPECT_EQ(BlpopSecondsFromTimeout(30000), 30u);
	EXPECT_EQ(BlpopSecondsFromTimeout(1000), 1u);
	EXPECT_EQ(BlpopSecondsFromTimeout(1001), 1u);
	EXPECT_EQ(BlpopSecondsFromTimeout(1999), 1u);
	EXPECT_EQ(BlpopSecondsFromTimeout(2000), 2u);
	EXPECT_EQ(BlpopSecondsFromTimeout(999), 1u);
	EXPECT_EQ(BlpopSecondsFromTimeout(1), 1u);
	EXPECT_EQ(BlpopSecondsFromTimeout(0), 30u);
}

TEST(BullConfig, AppliesDefaultsAliasesAndWrappedPlugin) {
	BullClientConfig defaults;
	ApplyConfigSource("", defaults);
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 6379);
	EXPECT_EQ(defaults.requestQueue, "graft.requests");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);

	BullClientConfig fromQueue;
	ApplyConfigSource(R"({"queue":"from-queue","rpcTimeoutMs":1500})", fromQueue);
	EXPECT_EQ(fromQueue.requestQueue, "from-queue");
	EXPECT_EQ(fromQueue.rpcTimeoutMs, 1500u);

	BullClientConfig requestQueueWins;
	ApplyConfigSource(R"({"requestQueue":"primary","queue":"ignored"})", requestQueueWins);
	EXPECT_EQ(requestQueueWins.requestQueue, "primary");

	BullClientConfig passwordIgnored;
	ApplyConfigSource(R"({"name":"BullPlugin","host":"redis.internal","password":"secret","requestQueue":"graft.requests"})", passwordIgnored);
	EXPECT_EQ(passwordIgnored.name, "BullPlugin");
	EXPECT_EQ(passwordIgnored.host, "redis.internal");
	EXPECT_EQ(passwordIgnored.requestQueue, "graft.requests");

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "BullPlugin",
					"host": "broker.internal",
					"port": 6380,
					"requestQueue": "graft.requests.netcore"
				}
			}
		}
	})";
	BullClientConfig nested;
	ApplyConfigSource(wrapped, nested);
	EXPECT_EQ(nested.name, "BullPlugin");
	EXPECT_EQ(nested.host, "broker.internal");
	EXPECT_EQ(nested.port, 6380);
	EXPECT_EQ(nested.requestQueue, "graft.requests.netcore");

	const auto path = std::filesystem::temp_directory_path() / "bull-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"libBullPlugin","host":"files.example","port":6381,"queue":"file-queue"})";
	}
	BullClientConfig fromFile;
	ApplyConfigSource(path.string(), fromFile);
	EXPECT_EQ(fromFile.name, "libBullPlugin");
	EXPECT_EQ(fromFile.host, "files.example");
	EXPECT_EQ(fromFile.port, 6381);
	EXPECT_EQ(fromFile.requestQueue, "file-queue");
	std::filesystem::remove(path);
}

TEST(BullServer, ConfigureValidatesNameWithoutConnecting) {
	BullServer server;
	EXPECT_THROW(server.configure("{}", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"BullPlugin"})", nullptr), std::runtime_error);
	EXPECT_NO_THROW(server.configure(R"({"name":"BullPlugin"})", AcceptProcess));
	EXPECT_NO_THROW(server.configure(R"({"name":"libBullPlugin","requestQueue":"graft.requests"})", AcceptProcess));
}

TEST(BullTransport, ClosedPortFailsFast) {
	TransportBull transport("127.0.0.1", 1, R"({"name":"BullPlugin","requestQueue":"graft.requests","rpcTimeoutMs":1000})");
	byte payload = 0x2a;
	EXPECT_THROW(transport.SendCommand(&payload, 1), std::runtime_error);
}

TEST(BullTransport, LiveEchoOneSendCommand) {
	const char* live = std::getenv("BULL_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "BULL_LIVE is not set; Redis round-trip is opt-in";
	}

	const std::string queue = "graft.requests.live." + std::to_string(
		static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
	const std::string config = std::string(R"({"name":"BullPlugin","host":"127.0.0.1","port":6379,"rpcTimeoutMs":30000,"requestQueue":")")
		+ queue + "\"}";

	BullServer server;
	ASSERT_NO_THROW(server.configure(config.c_str(), EchoProcess));
	std::thread serverThread([&server] { server.start(); });
	struct JoinServer {
		BullServer& server;
		std::thread& thread;
		~JoinServer() {
			server.stop();
			if (thread.joinable()) {
				thread.join();
			}
		}
	} joinServer{ server, serverThread };

	const std::vector<byte> payload{ 'e', 'c', 'h', 'o', '\n', '\0', '!' };
	std::vector<byte> actual;
	{
		TransportBull transport("127.0.0.1", 6379, config);
		std::exception_ptr failure;
		for (int attempt = 0; attempt < 20; ++attempt) {
			try {
				actual = transport.SendCommand(const_cast<byte*>(payload.data()), static_cast<int32_t>(payload.size()));
				failure = nullptr;
				break;
			}
			catch (const std::exception&) {
				failure = std::current_exception();
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
		}
		if (failure) {
			std::rethrow_exception(failure);
		}
	}

	EXPECT_EQ(actual, payload);
}
