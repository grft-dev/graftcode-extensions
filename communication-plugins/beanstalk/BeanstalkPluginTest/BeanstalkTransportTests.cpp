#include <gtest/gtest.h>

#include "TransportBeanstalk.h"
#include "BeanstalkServer.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
	using Graftcode::Plugins::Beanstalk::ApplyConfigSource;
	using Graftcode::Plugins::Beanstalk::BeanstalkClientConfig;
	using Graftcode::Plugins::Beanstalk::BeanstalkConnection;
	using Graftcode::Plugins::Beanstalk::BeanstalkServer;
	using Graftcode::Plugins::Beanstalk::DecodeJobBody;
	using Graftcode::Plugins::Beanstalk::EncodeJobBody;
	using Graftcode::Plugins::Beanstalk::JobEnvelope;
	using Graftcode::Plugins::Beanstalk::TransportBeanstalk;
	using Graftcode::Plugins::Beanstalk::TtrSecondsFromTimeout;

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

TEST(BeanstalkTransport, SendCommandRejectsInvalidPayloadArguments) {
	TransportBeanstalk transport("127.0.0.1", 11300, R"({"name":"BeanstalkPlugin","tube":"graft.requests"})");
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
			EXPECT_STREQ(error.what(), "invalid Beanstalk payload");
		}
	}
}

TEST(BeanstalkJobBody, RoundTripsNewlinesAndZeros) {
	JobEnvelope envelope;
	envelope.correlationId = "abc123";
	envelope.replyTube = "graft.replies.instance";
	envelope.payload = { 'a', '\n', '\0', 'b', '\r', '\n', 'c' };

	const std::vector<byte> encoded = EncodeJobBody(envelope);
	const JobEnvelope decoded = DecodeJobBody(encoded.data(), encoded.size());
	EXPECT_EQ(decoded.correlationId, envelope.correlationId);
	EXPECT_EQ(decoded.replyTube, envelope.replyTube);
	EXPECT_EQ(decoded.payload, envelope.payload);
}

TEST(BeanstalkJobBody, RejectsMissingHeader) {
	const byte payload[] = { 'n', 'o', '-', 'h', 'e', 'a', 'd', 'e', 'r' };
	EXPECT_THROW(DecodeJobBody(payload, sizeof(payload)), std::runtime_error);
}

TEST(BeanstalkTimeout, TtrRoundsUpToWholeSeconds) {
	EXPECT_EQ(TtrSecondsFromTimeout(30000), 30u);
	EXPECT_EQ(TtrSecondsFromTimeout(1), 1u);
	EXPECT_EQ(TtrSecondsFromTimeout(1000), 1u);
	EXPECT_EQ(TtrSecondsFromTimeout(1001), 2u);
	EXPECT_EQ(TtrSecondsFromTimeout(0), 30u);
}

TEST(BeanstalkConfig, AppliesDefaultsAliasesAndWrappedPlugin) {
	BeanstalkClientConfig defaults;
	ApplyConfigSource("", defaults);
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 11300);
	EXPECT_EQ(defaults.tube, "graft.requests");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);

	BeanstalkClientConfig fromQueue;
	ApplyConfigSource(R"({"queue":"from-queue","rpcTimeoutMs":1500})", fromQueue);
	EXPECT_EQ(fromQueue.tube, "from-queue");
	EXPECT_EQ(fromQueue.rpcTimeoutMs, 1500u);

	BeanstalkClientConfig tubeWins;
	ApplyConfigSource(R"({"tube":"primary","queue":"ignored"})", tubeWins);
	EXPECT_EQ(tubeWins.tube, "primary");

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "BeanstalkPlugin",
					"host": "broker.internal",
					"port": 11311,
					"tube": "graft.requests.netcore"
				}
			}
		}
	})";
	BeanstalkClientConfig nested;
	ApplyConfigSource(wrapped, nested);
	EXPECT_EQ(nested.name, "BeanstalkPlugin");
	EXPECT_EQ(nested.host, "broker.internal");
	EXPECT_EQ(nested.port, 11311);
	EXPECT_EQ(nested.tube, "graft.requests.netcore");

	const auto path = std::filesystem::temp_directory_path() / "beanstalk-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"libBeanstalkPlugin","host":"files.example","port":11312,"queue":"file-tube"})";
	}
	BeanstalkClientConfig fromFile;
	ApplyConfigSource(path.string(), fromFile);
	EXPECT_EQ(fromFile.name, "libBeanstalkPlugin");
	EXPECT_EQ(fromFile.host, "files.example");
	EXPECT_EQ(fromFile.port, 11312);
	EXPECT_EQ(fromFile.tube, "file-tube");
	std::filesystem::remove(path);
}

TEST(BeanstalkServer, ConfigureValidatesNameWithoutConnecting) {
	BeanstalkServer server;
	EXPECT_THROW(server.configure("{}", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"BeanstalkPlugin"})", nullptr), std::runtime_error);
	EXPECT_NO_THROW(server.configure(R"({"name":"BeanstalkPlugin"})", AcceptProcess));
	EXPECT_NO_THROW(server.configure(R"({"name":"libBeanstalkPlugin","tube":"graft.requests"})", AcceptProcess));
}

TEST(BeanstalkTransport, ClosedPortFailsFast) {
	TransportBeanstalk transport("127.0.0.1", 1, R"({"name":"BeanstalkPlugin","tube":"graft.requests","rpcTimeoutMs":1000})");
	byte payload = 0x2a;
	EXPECT_THROW(transport.SendCommand(&payload, 1), std::runtime_error);
}

TEST(BeanstalkTransport, LiveEchoDeletesRequestJob) {
	const char* live = std::getenv("BEANSTALK_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "BEANSTALK_LIVE is not set; broker round-trip is opt-in";
	}

	const std::string tube = "graft.requests.live." + std::to_string(
		static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
	const std::string config = std::string(R"({"name":"BeanstalkPlugin","host":"127.0.0.1","port":11300,"rpcTimeoutMs":30000,"tube":")")
		+ tube + "\"}";

	BeanstalkServer server;
	ASSERT_NO_THROW(server.configure(config.c_str(), EchoProcess));
	std::thread serverThread([&server] { server.start(); });
	struct JoinServer {
		BeanstalkServer& server;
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
		TransportBeanstalk transport("127.0.0.1", 11300, config);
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

	BeanstalkConnection probe;
	ASSERT_NO_THROW(probe.Connect("127.0.0.1", 11300));
	bool requestGone = false;
	for (int attempt = 0; attempt < 50; ++attempt) {
		const auto counts = probe.StatsTube(tube);
		if (counts.ready == 0 && counts.reserved == 0 && counts.delayed == 0 && counts.buried == 0) {
			requestGone = true;
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}

	EXPECT_TRUE(requestGone);
}
