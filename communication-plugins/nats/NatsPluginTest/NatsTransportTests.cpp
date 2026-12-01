#include <gtest/gtest.h>

#include "NatsClient.h"
#include "NatsServer.h"
#include "TransportNats.h"
#include "TransportPluginAbi.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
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
	using Graftcode::Plugins::Nats::DecodeNats;
	using Graftcode::Plugins::Nats::EncodeConnect;
	using Graftcode::Plugins::Nats::EncodePub;
	using Graftcode::Plugins::Nats::EncodeSub;
	using Graftcode::Plugins::Nats::LoadClientConfig;
	using Graftcode::Plugins::Nats::NatsFrameKind;
	using Graftcode::Plugins::Nats::NatsServer;
	using Graftcode::Plugins::Nats::TransportNats;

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

	bool AcceptProcess(const byte*, std::size_t, GraftcodeGateway::IServer::WriteResponseFn, void*)
	{
		return true;
	}

	std::vector<byte> Bytes(const std::string& text)
	{
		return std::vector<byte>(text.begin(), text.end());
	}

	void ExpectInvalidPayload(TransportNats& transport, byte* payload, int32_t length)
	{
		try {
			transport.SendCommand(payload, length);
			FAIL() << "SendCommand should reject an empty payload before connecting";
		}
		catch (const std::runtime_error& error) {
			EXPECT_STREQ(error.what(), "invalid NATS payload");
		}
	}
}

TEST(NatsProtocol, ConnectSubAndPubMatchTheTextProtocol)
{
	EXPECT_EQ(
		EncodeConnect(),
		"CONNECT {\"verbose\":false,\"pedantic\":false,\"tls_required\":false,"
		"\"lang\":\"cpp\",\"version\":\"1.0.0\",\"protocol\":1,\"echo\":false,"
		"\"headers\":true,\"no_responders\":true}\r\n");
	EXPECT_EQ(EncodeSub("_INBOX.abc.*", "", 1), "SUB _INBOX.abc.* 1\r\n");
	EXPECT_EQ(EncodeSub("graft.requests", "graft", 1), "SUB graft.requests graft 1\r\n");

	const byte payload[] = { 'a', '\r', '\n', '\0', 'b' };
	const std::vector<byte> encoded = EncodePub("graft.requests", "_INBOX.abc.1", payload, sizeof(payload));
	const std::string header = "PUB graft.requests _INBOX.abc.1 5\r\n";
	ASSERT_GE(encoded.size(), header.size() + sizeof(payload) + 2);
	EXPECT_EQ(std::string(encoded.begin(), encoded.begin() + static_cast<std::ptrdiff_t>(header.size())), header);
	EXPECT_EQ(std::vector<byte>(encoded.begin() + static_cast<std::ptrdiff_t>(header.size()), encoded.end() - 2),
		std::vector<byte>(payload, payload + sizeof(payload)));
	EXPECT_EQ(encoded[encoded.size() - 2], '\r');
	EXPECT_EQ(encoded[encoded.size() - 1], '\n');
}

TEST(NatsProtocol, MsgFramesKeepBinaryPayloads)
{
	std::vector<byte> buffer = Bytes("PING\r\nMSG graft.requests 1 _INBOX.abc.7 5\r\na\r\n");
	buffer.push_back('\0');
	buffer.push_back('b');
	const std::string rest = "\r\nMSG _INBOX.abc.7 1 3\r\nok!\r\n";
	buffer.insert(buffer.end(), rest.begin(), rest.end());

	const byte* data = buffer.data();
	std::size_t size = buffer.size();
	const auto ping = DecodeNats(data, size, 1024);
	ASSERT_EQ(ping.kind, NatsFrameKind::Ping);
	data += ping.consumed;
	size -= ping.consumed;

	const auto request = DecodeNats(data, size, 1024);
	ASSERT_EQ(request.kind, NatsFrameKind::Msg);
	EXPECT_EQ(request.subject, "graft.requests");
	EXPECT_EQ(request.replyTo, "_INBOX.abc.7");
	const std::vector<byte> expected{ 'a', '\r', '\n', '\0', 'b' };
	EXPECT_EQ(request.payload, expected);
	data += request.consumed;
	size -= request.consumed;

	const auto reply = DecodeNats(data, size, 1024);
	ASSERT_EQ(reply.kind, NatsFrameKind::Msg);
	EXPECT_EQ(reply.subject, "_INBOX.abc.7");
	EXPECT_TRUE(reply.replyTo.empty());
	EXPECT_EQ(reply.payload, Bytes("ok!"));
	EXPECT_EQ(reply.consumed, size);
}

TEST(NatsProtocol, PartialFrameNeedsMoreBytes)
{
	const auto headerOnly = Bytes("MSG graft.requests 1 4\r\nab");
	const auto partial = DecodeNats(headerOnly.data(), headerOnly.size(), 1024);
	EXPECT_EQ(partial.kind, NatsFrameKind::NeedMore);
	EXPECT_EQ(partial.consumed, 0u);

	const auto info = Bytes("INFO {\"max_payload\":1048576}\r\n");
	const auto decoded = DecodeNats(info.data(), info.size(), 1024);
	EXPECT_EQ(decoded.kind, NatsFrameKind::Info);
	EXPECT_EQ(decoded.text, "{\"max_payload\":1048576}");

	const auto error = Bytes("-ERR 'Permissions Violation'\r\n");
	const auto err = DecodeNats(error.data(), error.size(), 1024);
	EXPECT_EQ(err.kind, NatsFrameKind::Err);
	EXPECT_EQ(err.text, "'Permissions Violation'");
}

TEST(NatsProtocol, HeaderMessageSkipsHeaderBytes)
{
	const std::string headers = "NATS/1.0\r\nA: b\r\n\r\n";
	const std::string payload = "xyz";
	const std::string line = "HMSG subj 1 " + std::to_string(headers.size()) + " "
		+ std::to_string(headers.size() + payload.size()) + "\r\n";
	const std::string frame = line + headers + payload + "\r\n";
	const std::vector<byte> bytes = Bytes(frame);
	const auto decoded = DecodeNats(bytes.data(), bytes.size(), 1024);
	ASSERT_EQ(decoded.kind, NatsFrameKind::Msg);
	EXPECT_EQ(decoded.subject, "subj");
	EXPECT_EQ(decoded.payload, Bytes(payload));
	EXPECT_EQ(decoded.consumed, bytes.size());
	EXPECT_FALSE(decoded.noResponders);
}

TEST(NatsProtocol, NoRespondersStatusIsNotAPayload)
{
	const std::string headers = "NATS/1.0 503 No Responders\r\n\r\n";
	const std::string line = "HMSG _INBOX.abc.1 1 " + std::to_string(headers.size()) + " "
		+ std::to_string(headers.size()) + "\r\n";
	const std::string frame = line + headers + "\r\n";
	const std::vector<byte> bytes = Bytes(frame);
	const auto decoded = DecodeNats(bytes.data(), bytes.size(), 1024);
	ASSERT_EQ(decoded.kind, NatsFrameKind::Msg);
	EXPECT_EQ(decoded.subject, "_INBOX.abc.1");
	EXPECT_TRUE(decoded.noResponders);
	EXPECT_TRUE(decoded.payload.empty());
}

TEST(NatsConfig, DefaultsUrlAliasAndFallbackHost)
{
	const auto defaults = LoadClientConfig("", 0, "{}");
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 4222);
	EXPECT_EQ(defaults.subject, "graft.requests");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);
	EXPECT_EQ(defaults.url, "nats://localhost:4222");
	EXPECT_TRUE(defaults.name.empty());

	const auto fromUrl = LoadClientConfig(
		"10.0.0.1",
		9,
		R"({"url":"nats://broker.internal:4223","queue":"from-queue"})");
	EXPECT_EQ(fromUrl.host, "broker.internal");
	EXPECT_EQ(fromUrl.port, 4223);
	EXPECT_EQ(fromUrl.subject, "from-queue");

	const auto explicitWins = LoadClientConfig(
		"",
		0,
		R"({"url":"nats://from-url:4222","host":"explicit","port":4229,"subject":"primary","queue":"ignored"})");
	EXPECT_EQ(explicitWins.host, "explicit");
	EXPECT_EQ(explicitWins.port, 4229);
	EXPECT_EQ(explicitWins.subject, "primary");

	const auto fallback = LoadClientConfig("10.0.0.8", 4228, R"({"name":"libNatsPlugin"})");
	EXPECT_EQ(fallback.name, "libNatsPlugin");
	EXPECT_EQ(fallback.host, "10.0.0.8");
	EXPECT_EQ(fallback.port, 4228);

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "NatsPlugin",
					"host": "broker.internal",
					"port": 4224,
					"subject": "graft.requests.netcore"
				}
			}
		}
	})";
	const auto nested = LoadClientConfig("127.0.0.1", 1, wrapped);
	EXPECT_EQ(nested.host, "broker.internal");
	EXPECT_EQ(nested.port, 4224);
	EXPECT_EQ(nested.subject, "graft.requests.netcore");

	EXPECT_THROW(LoadClientConfig("", 0, R"({"name":"OtherPlugin"})"), std::runtime_error);
	EXPECT_THROW(LoadClientConfig("", 0, R"({"url":"tls://localhost:4222"})"), std::runtime_error);
	EXPECT_THROW(LoadClientConfig("", 0, "not-json"), std::runtime_error);

	const auto path = std::filesystem::temp_directory_path() / "nats-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"libNatsPlugin","url":"nats://files.example:4225","queue":"file-subject"})";
	}
	const auto fromFile = LoadClientConfig("127.0.0.1", 1, path.string());
	EXPECT_EQ(fromFile.name, "libNatsPlugin");
	EXPECT_EQ(fromFile.host, "files.example");
	EXPECT_EQ(fromFile.port, 4225);
	EXPECT_EQ(fromFile.subject, "file-subject");
	std::filesystem::remove(path);
}

TEST(NatsSmoke, ConfigureAndCreateTransportDoNotConnect)
{
	NatsServer server;
	EXPECT_NO_THROW(server.configure("{}", AcceptProcess));
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"NatsPlugin"})", nullptr), std::runtime_error);

	GraftcodeGateway::IServer* created = CreateServer();
	ASSERT_NE(created, nullptr);
	EXPECT_NO_THROW(created->configure(
		R"({"name":"NatsPlugin","host":"127.0.0.1","port":1,"subject":"graft.smoke"})",
		AcceptProcess));
	DestroyServer(created);

	char* errorMessage = nullptr;
	TransportPluginChannel* channel = CreateTransport(
		"127.0.0.1",
		1,
		R"({"host":"127.0.0.1","port":1,"subject":"graft.smoke"})",
		&errorMessage);
	ASSERT_NE(channel, nullptr) << (errorMessage != nullptr ? errorMessage : "");
	DestroyTransport(channel);
	TransportFreeBuffer(errorMessage);

	char* rejected = nullptr;
	TransportPluginChannel* bad = CreateTransport("127.0.0.1", 1, R"({"name":"OtherPlugin"})", &rejected);
	EXPECT_EQ(bad, nullptr);
	ASSERT_NE(rejected, nullptr);
	TransportFreeBuffer(rejected);
}

TEST(NatsSmoke, SendCommandRejectsEmptyPayloadWithoutSending)
{
	TransportNats transport("127.0.0.1", 1, R"({"name":"NatsPlugin","host":"127.0.0.1","port":1})");
	byte sample = 0x01;
	ExpectInvalidPayload(transport, nullptr, -1);
	ExpectInvalidPayload(transport, nullptr, 0);
	ExpectInvalidPayload(transport, nullptr, 8);
	ExpectInvalidPayload(transport, &sample, -5);
	ExpectInvalidPayload(transport, &sample, 0);
}

TEST(NatsLive, EchoOneSendCommand)
{
	const char* live = std::getenv("NATS_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "NATS_LIVE is not set; broker round-trip is opt-in";
	}

	const std::string subject = "graft.live." + std::to_string(
		static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
	const std::string config = std::string(
		R"({"name":"NatsPlugin","host":"127.0.0.1","port":4222,"rpcTimeoutMs":10000,"subject":")")
		+ subject + "\"}";

	NatsServer server;
	ASSERT_NO_THROW(server.configure(config.c_str(), EchoProcess));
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
		NatsServer& server;
		std::thread& thread;
		~StopServer()
		{
			server.stop();
			if (thread.joinable()) {
				thread.join();
			}
		}
	} guard{ server, serverThread };

	const std::vector<byte> payload{ 'e', 'c', 'h', 'o', '\r', '\n', '\0', '!' };
	std::vector<byte> actual;
	{
		TransportNats transport("127.0.0.1", 4222, config);
		std::exception_ptr failure;
		for (int attempt = 0; attempt < 50; ++attempt) {
			try {
				actual = transport.SendCommand(
					const_cast<byte*>(payload.data()),
					static_cast<int32_t>(payload.size()));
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
