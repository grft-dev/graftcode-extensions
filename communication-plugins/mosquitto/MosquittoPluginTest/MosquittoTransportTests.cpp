#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include "MosquittoClient.h"
#include "MosquittoServer.h"
#include "TransportMosquitto.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
	using Graftcode::Plugins::Mosquitto::ApplyConfigSource;
	using Graftcode::Plugins::Mosquitto::DecodePacket;
	using Graftcode::Plugins::Mosquitto::EncodeConnAck;
	using Graftcode::Plugins::Mosquitto::EncodeConnect;
	using Graftcode::Plugins::Mosquitto::EncodePingResp;
	using Graftcode::Plugins::Mosquitto::EncodePubAck;
	using Graftcode::Plugins::Mosquitto::EncodePublish;
	using Graftcode::Plugins::Mosquitto::EncodeSubAck;
	using Graftcode::Plugins::Mosquitto::EncodeSubscribe;
	using Graftcode::Plugins::Mosquitto::IsPluginName;
	using Graftcode::Plugins::Mosquitto::MosquittoClientConfig;
	using Graftcode::Plugins::Mosquitto::MosquittoRpcClient;
	using Graftcode::Plugins::Mosquitto::MosquittoServer;
	using Graftcode::Plugins::Mosquitto::MqttFramedSize;
	using Graftcode::Plugins::Mosquitto::MqttIncoming;
	using Graftcode::Plugins::Mosquitto::MqttMessage;
	using Graftcode::Plugins::Mosquitto::MqttPacketType;
	using Graftcode::Plugins::Mosquitto::TransportMosquitto;

#ifdef _WIN32
	using Socket = SOCKET;
	constexpr Socket kInvalidSocket = INVALID_SOCKET;
#else
	using Socket = int;
	constexpr Socket kInvalidSocket = -1;
#endif

	void CloseSocket(Socket socket)
	{
		if (socket == kInvalidSocket) {
			return;
		}
#ifdef _WIN32
		::shutdown(socket, SD_BOTH);
		closesocket(socket);
#else
		::shutdown(socket, SHUT_RDWR);
		::close(socket);
#endif
	}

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

	std::string ConfigJson(unsigned short port, const std::string& requestTopic, const std::string& replyTopic, std::uint32_t timeoutMs)
	{
		return std::string(R"({"name":"MosquittoPlugin","host":"127.0.0.1","port":)")
			+ std::to_string(port)
			+ R"(,"requestTopic":")" + requestTopic
			+ R"(","replyTopic":")" + replyTopic
			+ R"(","rpcTimeoutMs":)" + std::to_string(timeoutMs) + "}";
	}

	class TestBroker
	{
	public:
		TestBroker()
		{
#ifdef _WIN32
			WSADATA wsaData{};
			if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
				throw std::runtime_error("test broker WSAStartup failed");
			}
			started_ = true;
#endif
		}

		~TestBroker()
		{
			Stop();
#ifdef _WIN32
			if (started_) {
				WSACleanup();
			}
#endif
		}

		void Start()
		{
			listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (listen_ == kInvalidSocket) {
				throw std::runtime_error("test broker socket failed");
			}
			int yes = 1;
			::setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char*>(&yes), sizeof(yes));
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			address.sin_port = 0;
			if (::bind(listen_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0
				|| ::listen(listen_, 16) != 0) {
				throw std::runtime_error("test broker bind failed");
			}
			sockaddr_in actual{};
#ifdef _WIN32
			int length = sizeof(actual);
#else
			socklen_t length = sizeof(actual);
#endif
			if (::getsockname(listen_, reinterpret_cast<sockaddr*>(&actual), &length) != 0) {
				throw std::runtime_error("test broker getsockname failed");
			}
			port_ = ntohs(actual.sin_port);
			running_.store(true);
			acceptThread_ = std::thread([this] { AcceptLoop(); });
		}

		void Stop()
		{
			running_.store(false);
			CloseSocket(listen_);
			listen_ = kInvalidSocket;
			if (acceptThread_.joinable()) {
				acceptThread_.join();
			}
			std::vector<std::shared_ptr<Client>> snapshot;
			{
				std::lock_guard<std::mutex> lock(clientsMutex_);
				snapshot = clients_;
			}
			for (const auto& client : snapshot) {
				CloseClient(*client);
			}
			for (auto& worker : workers_) {
				if (worker.joinable()) {
					worker.join();
				}
			}
			workers_.clear();
		}

		unsigned short Port() const { return port_; }

		int CountSubscribers(const std::string& topic)
		{
			std::lock_guard<std::mutex> lock(clientsMutex_);
			int count = 0;
			for (const auto& client : clients_) {
				std::lock_guard<std::mutex> writeLock(client->writeMutex);
				if (std::find(client->filters.begin(), client->filters.end(), topic) != client->filters.end()) {
					++count;
				}
			}
			return count;
		}

		bool WaitForSubscribers(const std::string& topic, int needed, std::chrono::milliseconds timeout)
		{
			const auto deadline = std::chrono::steady_clock::now() + timeout;
			while (std::chrono::steady_clock::now() < deadline) {
				if (CountSubscribers(topic) >= needed) {
					return true;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
			return CountSubscribers(topic) >= needed;
		}

	private:
		struct Client
		{
			Socket socket{ kInvalidSocket };
			std::mutex writeMutex;
			std::vector<std::string> filters;
			std::uint16_t nextId{ 1 };
		};

		static void CloseClient(Client& client)
		{
			std::lock_guard<std::mutex> lock(client.writeMutex);
			CloseSocket(client.socket);
			client.socket = kInvalidSocket;
		}

		void AcceptLoop()
		{
			while (running_.load()) {
				fd_set readSet;
				FD_ZERO(&readSet);
				if (listen_ == kInvalidSocket) {
					return;
				}
				FD_SET(listen_, &readSet);
				timeval tv{};
				tv.tv_sec = 0;
				tv.tv_usec = 200000;
#ifdef _WIN32
				const int selected = ::select(0, &readSet, nullptr, nullptr, &tv);
#else
				const int selected = ::select(static_cast<int>(listen_) + 1, &readSet, nullptr, nullptr, &tv);
#endif
				if (selected <= 0) {
					continue;
				}
				const Socket accepted = ::accept(listen_, nullptr, nullptr);
				if (accepted == kInvalidSocket) {
					continue;
				}
				if (!running_.load()) {
					CloseSocket(accepted);
					return;
				}
				auto client = std::make_shared<Client>();
				client->socket = accepted;
				{
					std::lock_guard<std::mutex> lock(clientsMutex_);
					clients_.push_back(client);
				}
				workers_.emplace_back([this, client] { Serve(client); });
			}
		}

		static void SendAll(Socket socket, const std::vector<byte>& bytes)
		{
			std::size_t sentTotal = 0;
			while (sentTotal < bytes.size()) {
				const int chunk = static_cast<int>(std::min<std::size_t>(bytes.size() - sentTotal, 1u << 20));
#ifdef _WIN32
				const int sent = ::send(socket, reinterpret_cast<const char*>(bytes.data() + sentTotal), chunk, 0);
#else
				const ssize_t sent = ::send(socket, reinterpret_cast<const char*>(bytes.data() + sentTotal), static_cast<std::size_t>(chunk), 0);
#endif
				if (sent <= 0) {
					throw std::runtime_error("test broker send failed");
				}
				sentTotal += static_cast<std::size_t>(sent);
			}
		}

		void Send(const std::shared_ptr<Client>& client, const std::vector<byte>& bytes)
		{
			std::lock_guard<std::mutex> lock(client->writeMutex);
			SendAll(client->socket, bytes);
		}

		bool ReadMore(const std::shared_ptr<Client>& client, std::vector<byte>& buffer)
		{
			fd_set readSet;
			FD_ZERO(&readSet);
			FD_SET(client->socket, &readSet);
			timeval tv{};
			tv.tv_sec = 0;
			tv.tv_usec = 200000;
#ifdef _WIN32
			const int selected = ::select(0, &readSet, nullptr, nullptr, &tv);
#else
			const int selected = ::select(static_cast<int>(client->socket) + 1, &readSet, nullptr, nullptr, &tv);
#endif
			if (selected <= 0) {
				return running_.load();
			}
			char chunk[4096];
#ifdef _WIN32
			const int received = ::recv(client->socket, chunk, static_cast<int>(sizeof(chunk)), 0);
#else
			const ssize_t received = ::recv(client->socket, chunk, sizeof(chunk), 0);
#endif
			if (received <= 0) {
				return false;
			}
			buffer.insert(buffer.end(), reinterpret_cast<const byte*>(chunk), reinterpret_cast<const byte*>(chunk) + received);
			return true;
		}

		void Fanout(const MqttIncoming& packet)
		{
			std::vector<std::shared_ptr<Client>> snapshot;
			{
				std::lock_guard<std::mutex> lock(clientsMutex_);
				snapshot = clients_;
			}
			for (const auto& dest : snapshot) {
				std::lock_guard<std::mutex> lock(dest->writeMutex);
				if (std::find(dest->filters.begin(), dest->filters.end(), packet.topic) == dest->filters.end()) {
					continue;
				}
				MqttMessage message;
				message.topic = packet.topic;
				message.payload = packet.payload;
				if (packet.properties.hasResponseTopic) {
					message.responseTopic = packet.properties.responseTopic;
				}
				message.includeCorrelation = packet.properties.hasCorrelationData;
				message.correlationData = packet.properties.correlationData;
				std::uint16_t packetId = dest->nextId++;
				if (dest->nextId == 0) {
					dest->nextId = 1;
				}
				SendAll(dest->socket, EncodePublish(message, packetId));
			}
		}

		void OnPacket(const std::shared_ptr<Client>& client, const MqttIncoming& packet)
		{
			if (packet.type == MqttPacketType::Connect) {
				const std::vector<byte> limits{ 0x21, 0x00, 20 };
				Send(client, EncodeConnAck(0, limits));
				return;
			}
			if (packet.type == MqttPacketType::Subscribe) {
				{
					std::lock_guard<std::mutex> lock(client->writeMutex);
					client->filters = packet.subscriptions;
				}
				std::vector<std::uint8_t> reasons(packet.subscriptions.size(), 0x01);
				Send(client, EncodeSubAck(packet.packetId, reasons));
				return;
			}
			if (packet.type == MqttPacketType::Publish) {
				if (CountSubscribers(packet.topic) == 0) {
					Send(client, EncodePubAck(packet.packetId, 0x10));
					return;
				}
				Send(client, EncodePubAck(packet.packetId, 0));
				Fanout(packet);
				return;
			}
			if (packet.type == MqttPacketType::PingReq) {
				Send(client, EncodePingResp());
			}
		}

		void Serve(const std::shared_ptr<Client>& client)
		{
			try {
				std::vector<byte> buffer;
				while (running_.load()) {
					const auto total = MqttFramedSize(buffer.data(), buffer.size());
					if (!total.has_value() || buffer.size() < *total) {
						if (!ReadMore(client, buffer)) {
							break;
						}
						continue;
					}
					const MqttIncoming packet = DecodePacket(buffer.data(), *total);
					buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(*total));
					if (packet.type == MqttPacketType::Disconnect) {
						break;
					}
					OnPacket(client, packet);
				}
			}
			catch (...) {
			}
			CloseClient(*client);
			std::lock_guard<std::mutex> lock(clientsMutex_);
			clients_.erase(std::remove(clients_.begin(), clients_.end(), client), clients_.end());
		}

		Socket listen_{ kInvalidSocket };
		unsigned short port_{ 0 };
		std::atomic_bool running_{ false };
		std::mutex clientsMutex_;
		std::vector<std::shared_ptr<Client>> clients_;
		std::vector<std::thread> workers_;
		std::thread acceptThread_;
#ifdef _WIN32
		bool started_{ false };
#endif
	};

	struct RunningServer
	{
		MosquittoServer server;
		std::thread thread;

		explicit RunningServer(const std::string& configJson)
		{
			server.configure(configJson.c_str(), EchoProcess);
			thread = std::thread([this] { server.start(); });
		}

		~RunningServer()
		{
			server.stop();
			if (thread.joinable()) {
				thread.join();
			}
		}
	};
}

TEST(MosquittoNames, AcceptsLibraryNames) {
	EXPECT_TRUE(IsPluginName("MosquittoPlugin"));
	EXPECT_TRUE(IsPluginName("libMosquittoPlugin"));
	EXPECT_FALSE(IsPluginName("OtherPlugin"));
}

TEST(MosquittoConfig, AppliesDefaultsAliasesAndWrappedPlugin) {
	MosquittoClientConfig defaults;
	ApplyConfigSource("", defaults);
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 1883);
	EXPECT_EQ(defaults.requestTopic, "graft/requests");
	EXPECT_EQ(defaults.replyTopic, "graft/replies");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);
	EXPECT_TRUE(defaults.username.empty());
	EXPECT_TRUE(defaults.password.empty());

	MosquittoClientConfig aliased;
	ApplyConfigSource(R"({"queue":"from-queue","replyQueue":"from-reply","username":"user","password":"secret","rpcTimeoutMs":1500})", aliased);
	EXPECT_EQ(aliased.requestTopic, "from-queue");
	EXPECT_EQ(aliased.replyTopic, "from-reply");
	EXPECT_EQ(aliased.username, "user");
	EXPECT_EQ(aliased.password, "secret");
	EXPECT_EQ(aliased.rpcTimeoutMs, 1500u);

	MosquittoClientConfig topicWins;
	ApplyConfigSource(R"({"requestTopic":"primary","queue":"ignored","replyTopic":"replies","replyQueue":"ignored-reply"})", topicWins);
	EXPECT_EQ(topicWins.requestTopic, "primary");
	EXPECT_EQ(topicWins.replyTopic, "replies");

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "MosquittoPlugin",
					"host": "broker.internal",
					"port": 1884,
					"requestTopic": "graft/requests/netcore",
					"replyTopic": "graft/replies/netcore"
				}
			}
		}
	})";
	MosquittoClientConfig nested;
	ApplyConfigSource(wrapped, nested);
	EXPECT_EQ(nested.name, "MosquittoPlugin");
	EXPECT_EQ(nested.host, "broker.internal");
	EXPECT_EQ(nested.port, 1884);
	EXPECT_EQ(nested.requestTopic, "graft/requests/netcore");
	EXPECT_EQ(nested.replyTopic, "graft/replies/netcore");

	const auto path = std::filesystem::temp_directory_path() / "mosquitto-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"libMosquittoPlugin","host":"files.example","port":1885,"queue":"file-topic","replyQueue":"file-replies"})";
	}
	MosquittoClientConfig fromFile;
	ApplyConfigSource(path.string(), fromFile);
	EXPECT_EQ(fromFile.name, "libMosquittoPlugin");
	EXPECT_EQ(fromFile.host, "files.example");
	EXPECT_EQ(fromFile.port, 1885);
	EXPECT_EQ(fromFile.requestTopic, "file-topic");
	EXPECT_EQ(fromFile.replyTopic, "file-replies");
	std::filesystem::remove(path);
}

TEST(MosquittoCodec, ConnectPublishAndForeignPackets) {
	const std::vector<byte> anonymous = EncodeConnect("client-1", "", "", 60);
	const MqttIncoming connect = DecodePacket(anonymous.data(), anonymous.size());
	EXPECT_EQ(connect.type, MqttPacketType::Connect);
	EXPECT_EQ(connect.protocolName, "MQTT");
	EXPECT_EQ(connect.protocolVersion, 5);
	EXPECT_EQ(connect.connectFlags, 0x02);
	EXPECT_EQ(connect.keepAlive, 60);
	EXPECT_EQ(connect.clientId, "client-1");
	EXPECT_THROW(EncodeConnect("client-1", "", "secret", 60), std::runtime_error);

	const std::vector<byte> authenticated = EncodeConnect("client-2", "user", "secret", 30);
	const MqttIncoming withPassword = DecodePacket(authenticated.data(), authenticated.size());
	EXPECT_EQ(withPassword.connectFlags, 0xC2);
	EXPECT_EQ(withPassword.username, "user");
	EXPECT_EQ(withPassword.password, (std::vector<byte>{ 's', 'e', 'c', 'r', 'e', 't' }));

	MqttMessage message;
	message.topic = "graft/requests";
	message.responseTopic = "graft/replies";
	message.includeCorrelation = true;
	message.correlationData = { 0x00, 0x61, 0xff };
	message.payload.assign(200, 0x5a);
	message.payload[3] = 0;
	const std::vector<byte> publish = EncodePublish(message, 7);
	ASSERT_GT(publish.size(), 2u);
	EXPECT_EQ(publish[0], 0x32);
	EXPECT_NE(publish[1] & 0x80, 0);
	const MqttIncoming decoded = DecodePacket(publish.data(), publish.size());
	EXPECT_EQ(decoded.type, MqttPacketType::Publish);
	EXPECT_EQ(decoded.qos, 1);
	EXPECT_EQ(decoded.packetId, 7);
	EXPECT_EQ(decoded.properties.responseTopic, "graft/replies");
	EXPECT_TRUE(decoded.properties.hasCorrelationData);
	EXPECT_EQ(decoded.properties.correlationData, message.correlationData);
	EXPECT_EQ(decoded.payload, message.payload);

	const std::vector<byte> subscribe = EncodeSubscribe("graft/requests", 4);
	EXPECT_EQ(subscribe[0], 0x82);
	const MqttIncoming sub = DecodePacket(subscribe.data(), subscribe.size());
	ASSERT_EQ(sub.subscriptions.size(), 1u);
	EXPECT_EQ(sub.subscriptions[0], "graft/requests");
	ASSERT_EQ(sub.subscriptionOptions.size(), 1u);
	EXPECT_EQ(sub.subscriptionOptions[0], 0x01);

	const byte foreignConnAck[] = {
		0x20, 0x12,
		0x00, 0x00,
		0x0F,
		0x26, 0x00, 0x01, 'k', 0x00, 0x01, 'v',
		0x1F, 0x00, 0x02, 'o', 'k',
		0x21, 0x00, 0x05
	};
	const MqttIncoming connAck = DecodePacket(foreignConnAck, sizeof(foreignConnAck));
	EXPECT_EQ(connAck.type, MqttPacketType::ConnAck);
	EXPECT_EQ(connAck.reasonCode, 0);
	EXPECT_EQ(connAck.properties.reasonString, "ok");
	EXPECT_TRUE(connAck.properties.hasReceiveMaximum);
	EXPECT_EQ(connAck.properties.receiveMaximum, 5);

	const byte foreignPublish[] = {
		0x32, 0x14,
		0x00, 0x01, 't',
		0x00, 0x01,
		0x0D,
		0x01, 0x01,
		0x08, 0x00, 0x03, 'a', '/', 'b',
		0x09, 0x00, 0x02, 0x00, 0x61,
		'Z'
	};
	const MqttIncoming foreign = DecodePacket(foreignPublish, sizeof(foreignPublish));
	EXPECT_EQ(foreign.properties.responseTopic, "a/b");
	EXPECT_EQ(foreign.properties.correlationData, (std::vector<byte>{ 0x00, 0x61 }));
	EXPECT_EQ(foreign.payload, (std::vector<byte>{ 'Z' }));
	EXPECT_EQ(foreignPublish[10], 0x08);
	EXPECT_EQ(foreignPublish[16], 0x09);

	const byte shortAck[] = { 0x40, 0x02, 0x00, 0x07 };
	const MqttIncoming shortPubAck = DecodePacket(shortAck, sizeof(shortAck));
	EXPECT_EQ(shortPubAck.type, MqttPacketType::PubAck);
	EXPECT_EQ(shortPubAck.packetId, 7);
	EXPECT_EQ(shortPubAck.reasonCode, 0);

	const byte rejectedAck[] = { 0x40, 0x04, 0x00, 0x09, 0x80, 0x00 };
	const MqttIncoming rejected = DecodePacket(rejectedAck, sizeof(rejectedAck));
	EXPECT_EQ(rejected.packetId, 9);
	EXPECT_EQ(rejected.reasonCode, 0x80);

	const byte onlyType = 0x32;
	EXPECT_FALSE(MqttFramedSize(&onlyType, 1).has_value());
	EXPECT_THROW(DecodePacket(anonymous.data(), 2), std::runtime_error);
}

TEST(MosquittoServer, ConfigureValidatesNameWithoutConnecting) {
	MosquittoServer server;
	EXPECT_THROW(server.configure("{}", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"MosquittoPlugin"})", nullptr), std::runtime_error);
	EXPECT_NO_THROW(server.configure(R"({"name":"MosquittoPlugin"})", AcceptProcess));
	EXPECT_NO_THROW(server.configure(R"({"name":"libMosquittoPlugin","requestTopic":"graft/requests"})", AcceptProcess));
}

TEST(MosquittoTransport, SendCommandRejectsInvalidPayloadArguments) {
	TransportMosquitto transport("127.0.0.1", 1883, R"({"name":"MosquittoPlugin"})");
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
			EXPECT_STREQ(error.what(), "invalid Mosquitto payload");
		}
	}
	EXPECT_THROW(TransportMosquitto("127.0.0.1", 1883, R"({"name":"Nope"})"), std::runtime_error);
}

TEST(MosquittoTransport, ClosedPortFailsFast) {
	TransportMosquitto transport("127.0.0.1", 1, R"({"name":"MosquittoPlugin","rpcTimeoutMs":1000})");
	byte payload = 0x2a;
	EXPECT_THROW(transport.SendCommand(&payload, 1), std::runtime_error);
}

TEST(MosquittoTransport, InProcessEchoAndSharedReplyTopic) {
	TestBroker broker;
	broker.Start();
	const std::string request = "graft/requests/echo";
	const std::string reply = "graft/replies/shared";
	const std::string config = ConfigJson(broker.Port(), request, reply, 5000);
	RunningServer server(config);
	ASSERT_TRUE(broker.WaitForSubscribers(request, 1, std::chrono::seconds(5)));

	const std::vector<byte> payload{ 'e', 'c', 'h', 'o', '\n', '\0', '!' };
	{
		TransportMosquitto transport("127.0.0.1", broker.Port(), config);
		const std::vector<byte> actual = transport.SendCommand(
			const_cast<byte*>(payload.data()),
			static_cast<int32_t>(payload.size()));
		EXPECT_EQ(actual, payload);
	}

	MosquittoClientConfig clientConfig;
	ApplyConfigSource(config, clientConfig);
	MosquittoRpcClient first(clientConfig);
	MosquittoRpcClient second(clientConfig);
	first.Connect();
	second.Connect();
	ASSERT_TRUE(broker.WaitForSubscribers(reply, 2, std::chrono::seconds(5)));

	const std::vector<byte> left{ 'l', 'e', 'f', 't' };
	const std::vector<byte> right{ 'r', 'i', 'g', 'h', 't' };
	std::vector<byte> leftResult;
	std::vector<byte> rightResult;
	std::thread leftCall([&] {
		leftResult = first.Call(left.data(), left.size());
	});
	std::thread rightCall([&] {
		rightResult = second.Call(right.data(), right.size());
	});
	leftCall.join();
	rightCall.join();
	EXPECT_EQ(leftResult, left);
	EXPECT_EQ(rightResult, right);

	TransportMosquitto parallel("127.0.0.1", broker.Port(), config);
	constexpr int kCalls = 4;
	std::vector<std::vector<byte>> results(kCalls);
	std::vector<std::thread> calls;
	for (int i = 0; i < kCalls; ++i) {
		calls.emplace_back([&, i] {
			const std::vector<byte> body{ static_cast<byte>('A' + i), 0x00, static_cast<byte>(i) };
			results[i] = parallel.SendCommand(const_cast<byte*>(body.data()), static_cast<int32_t>(body.size()));
		});
	}
	for (auto& call : calls) {
		call.join();
	}
	for (int i = 0; i < kCalls; ++i) {
		const std::vector<byte> body{ static_cast<byte>('A' + i), 0x00, static_cast<byte>(i) };
		EXPECT_EQ(results[i], body);
	}
}

TEST(MosquittoTransport, CallRetriesUntilSubscriberAppears) {
	TestBroker broker;
	broker.Start();
	const std::string request = "graft/requests/late";
	const std::string reply = "graft/replies/late";
	const std::string config = ConfigJson(broker.Port(), request, reply, 5000);

	const std::vector<byte> payload{ 'l', 'a', 't', 'e' };
	std::vector<byte> actual;
	std::exception_ptr failure;
	std::thread call([&] {
		try {
			TransportMosquitto transport("127.0.0.1", broker.Port(), config);
			actual = transport.SendCommand(
				const_cast<byte*>(payload.data()),
				static_cast<int32_t>(payload.size()));
		}
		catch (...) {
			failure = std::current_exception();
		}
	});

	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	RunningServer server(config);
	call.join();
	if (failure) {
		std::rethrow_exception(failure);
	}
	EXPECT_EQ(actual, payload);
}

TEST(MosquittoTransport, LiveEchoSendsOneCommand) {
	const char* live = std::getenv("MOSQUITTO_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "MOSQUITTO_LIVE is not set; broker round-trip is opt-in";
	}

	const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
	const std::string request = "graft/requests/live/" + stamp;
	const std::string reply = "graft/replies/live/" + stamp;
	const std::string config = ConfigJson(1883, request, reply, 5000);
	RunningServer server(config);
	std::this_thread::sleep_for(std::chrono::milliseconds(300));

	const std::vector<byte> payload{ 'e', 'c', 'h', 'o', '\n', '\0', '!' };
	std::vector<byte> actual;
	{
		TransportMosquitto transport("127.0.0.1", 1883, config);
		std::exception_ptr failure;
		for (int attempt = 0; attempt < 10; ++attempt) {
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
	}
	EXPECT_EQ(actual, payload);
}
