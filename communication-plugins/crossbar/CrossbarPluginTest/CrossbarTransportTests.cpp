#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include <gtest/gtest.h>

#include "CrossbarClient.h"
#include "CrossbarServer.h"
#include "TransportCrossbar.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
	using Graftcode::Plugins::Crossbar::ApplyConfigSource;
	using Graftcode::Plugins::Crossbar::Base64Decode;
	using Graftcode::Plugins::Crossbar::Base64Encode;
	using Graftcode::Plugins::Crossbar::CrossbarClientConfig;
	using Graftcode::Plugins::Crossbar::CrossbarServer;
	using Graftcode::Plugins::Crossbar::TransportCrossbar;
	using Graftcode::Plugins::Crossbar::WampConnection;
	using Graftcode::Plugins::Crossbar::WebSocketAcceptKey;

#ifdef _WIN32
	using SocketHandle = SOCKET;
	constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
	using SocketHandle = int;
	constexpr SocketHandle kInvalidSocket = -1;
#endif

	void CloseSocket(SocketHandle socket)
	{
		if (socket == kInvalidSocket) {
			return;
		}
#ifdef _WIN32
		::closesocket(socket);
#else
		::close(socket);
#endif
	}

	void SetReceiveTimeout(SocketHandle socket)
	{
#ifdef _WIN32
		DWORD timeout = 5000;
		::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
		timeval timeout{};
		timeout.tv_sec = 5;
		::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
	}

	void ReceiveExact(SocketHandle socket, unsigned char* destination, std::size_t size)
	{
		std::size_t got = 0;
		while (got < size) {
#ifdef _WIN32
			const int received = ::recv(socket, reinterpret_cast<char*>(destination + got), static_cast<int>(size - got), 0);
#else
			const ssize_t received = ::recv(socket, destination + got, size - got, 0);
#endif
			if (received <= 0) {
				throw std::runtime_error("test websocket peer closed");
			}
			got += static_cast<std::size_t>(received);
		}
	}

	std::string ReceiveHttp(SocketHandle socket)
	{
		std::string header;
		char chunk[1];
		while (header.find("\r\n\r\n") == std::string::npos) {
#ifdef _WIN32
			const int received = ::recv(socket, chunk, 1, 0);
#else
			const ssize_t received = ::recv(socket, chunk, 1, 0);
#endif
			if (received <= 0) {
				throw std::runtime_error("test websocket peer closed during handshake");
			}
			header.push_back(chunk[0]);
			if (header.size() > 8192) {
				throw std::runtime_error("test websocket handshake is too large");
			}
		}
		return header;
	}

	std::string HeaderValue(const std::string& header, const std::string& name)
	{
		const std::string needle = name + ":";
		auto pos = header.find(needle);
		if (pos == std::string::npos) {
			return {};
		}
		pos += needle.size();
		while (pos < header.size() && header[pos] == ' ') {
			++pos;
		}
		const auto end = header.find("\r\n", pos);
		return header.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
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
}

TEST(CrossbarCodec, Base64RoundTripsBinaryAndRfcAcceptKey) {
	const byte binary[] = { 'a', '\0', '\n', 0xff, 'Z' };
	const std::string encoded = Base64Encode(binary, sizeof(binary));
	EXPECT_EQ(Base64Decode(encoded), std::vector<byte>(binary, binary + sizeof(binary)));
	EXPECT_EQ(encoded.back(), '=');
	EXPECT_EQ(Base64Decode(encoded.substr(0, encoded.size() - 1)), std::vector<byte>(binary, binary + sizeof(binary)));
	EXPECT_EQ(Base64Encode(reinterpret_cast<const byte*>("hello"), 5), "aGVsbG8=");
	EXPECT_EQ(Base64Encode(nullptr, 0), "");
	EXPECT_TRUE(Base64Decode("").empty());
	EXPECT_THROW(Base64Decode("@@@@"), std::runtime_error);
	EXPECT_EQ(WebSocketAcceptKey("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST(CrossbarConfig, AppliesDefaultsAliasesAndWrappedPlugin) {
	CrossbarClientConfig defaults;
	ApplyConfigSource("", defaults);
	EXPECT_EQ(defaults.host, "localhost");
	EXPECT_EQ(defaults.port, 8080);
	EXPECT_EQ(defaults.realm, "realm1");
	EXPECT_EQ(defaults.procedure, "graft.invoke");
	EXPECT_EQ(defaults.path, "/ws");
	EXPECT_EQ(defaults.rpcTimeoutMs, 30000u);

	CrossbarClientConfig fromQueue;
	ApplyConfigSource(R"({"queue":"graft.invoke.netcore","path":"ws","rpcTimeoutMs":1500})", fromQueue);
	EXPECT_EQ(fromQueue.procedure, "graft.invoke.netcore");
	EXPECT_EQ(fromQueue.path, "/ws");
	EXPECT_EQ(fromQueue.rpcTimeoutMs, 1500u);

	CrossbarClientConfig procedureWins;
	ApplyConfigSource(R"({"procedure":"primary","queue":"ignored","realm":"realm9"})", procedureWins);
	EXPECT_EQ(procedureWins.procedure, "primary");
	EXPECT_EQ(procedureWins.realm, "realm9");

	const char* wrapped = R"({
		"configurations": {
			"graft.nuget.netapp": {
				"plugin": {
					"name": "CrossbarPlugin",
					"host": "router.internal",
					"port": 18080,
					"procedure": "graft.invoke.netcore",
					"path": "/ws"
				}
			}
		}
	})";
	CrossbarClientConfig nested;
	ApplyConfigSource(wrapped, nested);
	EXPECT_EQ(nested.name, "CrossbarPlugin");
	EXPECT_EQ(nested.host, "router.internal");
	EXPECT_EQ(nested.port, 18080);
	EXPECT_EQ(nested.procedure, "graft.invoke.netcore");
	EXPECT_EQ(nested.path, "/ws");

	const auto path = std::filesystem::temp_directory_path() / "crossbar-plugin-config.json";
	{
		std::ofstream file(path);
		file << R"({"name":"libCrossbarPlugin","host":"files.example","port":18081,"queue":"file.proc"})";
	}
	CrossbarClientConfig fromFile;
	ApplyConfigSource(path.string(), fromFile);
	EXPECT_EQ(fromFile.name, "libCrossbarPlugin");
	EXPECT_EQ(fromFile.host, "files.example");
	EXPECT_EQ(fromFile.port, 18081);
	EXPECT_EQ(fromFile.procedure, "file.proc");
	std::filesystem::remove(path);

	CrossbarClientConfig invalidPort;
	EXPECT_THROW(ApplyConfigSource(R"({"port":0})", invalidPort), std::runtime_error);
	EXPECT_THROW(ApplyConfigSource(R"({"port":-1})", invalidPort), std::runtime_error);
}

TEST(CrossbarServer, ConfigureValidatesNameWithoutConnecting) {
	CrossbarServer server;
	EXPECT_THROW(server.configure("{}", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
	EXPECT_THROW(server.configure(R"({"name":"CrossbarPlugin"})", nullptr), std::runtime_error);
	EXPECT_THROW(server.configure("", AcceptProcess), std::runtime_error);
	EXPECT_NO_THROW(server.configure(R"({"name":"CrossbarPlugin"})", AcceptProcess));
	EXPECT_NO_THROW(server.configure(
		R"({"name":"libCrossbarPlugin","host":"127.0.0.1","port":1,"queue":"graft.invoke"})",
		AcceptProcess));
}

TEST(CrossbarTransport, SendCommandRejectsInvalidPayloadArguments) {
	TransportCrossbar transport("127.0.0.1", 18080, R"({"name":"CrossbarPlugin","procedure":"graft.invoke"})");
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
			EXPECT_STREQ(error.what(), "invalid Crossbar payload");
		}
	}
}

TEST(CrossbarTransport, ClosedPortFailsFast) {
	TransportCrossbar transport("127.0.0.1", 1, R"({"name":"CrossbarPlugin","procedure":"graft.invoke","rpcTimeoutMs":1000})");
	byte payload = 0x2a;
	EXPECT_THROW(transport.SendCommand(&payload, 1), std::runtime_error);
}

TEST(CrossbarWebSocket, HandshakeAndMaskedTextRoundTrip) {
#ifdef _WIN32
	WSADATA wsaData{};
	ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);
#endif

	const SocketHandle listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	ASSERT_NE(listener, kInvalidSocket);
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = 0;
	ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
	ASSERT_EQ(::listen(listener, 1), 0);
	sockaddr_in bound{};
#ifdef _WIN32
	int boundLength = sizeof(bound);
#else
	socklen_t boundLength = sizeof(bound);
#endif
	ASSERT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&bound), &boundLength), 0);
	const unsigned short port = ntohs(bound.sin_port);

	std::string received;
	std::exception_ptr peerError;
	std::thread peer([&] {
		try {
			const SocketHandle client = ::accept(listener, nullptr, nullptr);
			if (client == kInvalidSocket) {
				throw std::runtime_error("accept failed");
			}
			SetReceiveTimeout(client);
			const std::string header = ReceiveHttp(client);
			const std::string key = HeaderValue(header, "Sec-WebSocket-Key");
			if (header.find("GET /ws HTTP/1.1") == std::string::npos) {
				throw std::runtime_error("missing request line");
			}
			if (header.find("Sec-WebSocket-Protocol: wamp.2.json") == std::string::npos) {
				throw std::runtime_error("missing wamp.2.json subprotocol");
			}
			const std::string response =
				"HTTP/1.1 101 Switching Protocols\r\n"
				"Upgrade: websocket\r\n"
				"Connection: Upgrade\r\n"
				"Sec-WebSocket-Accept: " + WebSocketAcceptKey(key) + "\r\n"
				"Sec-WebSocket-Protocol: wamp.2.json\r\n"
				"\r\n";
#ifdef _WIN32
			if (::send(client, response.data(), static_cast<int>(response.size()), 0) <= 0) {
				throw std::runtime_error("handshake send failed");
			}
#else
			if (::send(client, response.data(), response.size(), 0) <= 0) {
				throw std::runtime_error("handshake send failed");
			}
#endif
			unsigned char prefix[2];
			ReceiveExact(client, prefix, sizeof(prefix));
			if (prefix[0] != 0x81 || (prefix[1] & 0x80) == 0) {
				throw std::runtime_error("client frame is not a masked text frame");
			}
			const std::size_t length = prefix[1] & 0x7f;
			if (length != 5) {
				throw std::runtime_error("unexpected client frame length");
			}
			unsigned char mask[4];
			ReceiveExact(client, mask, sizeof(mask));
			std::vector<unsigned char> encoded(length);
			ReceiveExact(client, encoded.data(), encoded.size());
			received.resize(length);
			for (std::size_t i = 0; i < length; ++i) {
				received[i] = static_cast<char>(encoded[i] ^ mask[i % 4]);
			}
			const unsigned char reply[] = { 0x81, 2, 'o', 'k' };
#ifdef _WIN32
			if (::send(client, reinterpret_cast<const char*>(reply), static_cast<int>(sizeof(reply)), 0) <= 0) {
				throw std::runtime_error("reply send failed");
			}
#else
			if (::send(client, reply, sizeof(reply), 0) <= 0) {
				throw std::runtime_error("reply send failed");
			}
#endif
			CloseSocket(client);
		}
		catch (...) {
			peerError = std::current_exception();
		}
	});

	{
		WampConnection connection;
		ASSERT_NO_THROW(connection.Connect("127.0.0.1", port, "/ws"));
		connection.SendText("hello");
		const auto message = connection.ReadText(5000);
		ASSERT_TRUE(message.has_value());
		EXPECT_EQ(*message, "ok");
	}

	peer.join();
	CloseSocket(listener);
#ifdef _WIN32
	WSACleanup();
#endif
	if (peerError) {
		std::rethrow_exception(peerError);
	}
	EXPECT_EQ(received, "hello");
}

TEST(CrossbarTransport, LiveEcho) {
	const char* live = std::getenv("CROSSBAR_LIVE");
	if (live == nullptr || std::string(live) != "1") {
		GTEST_SKIP() << "CROSSBAR_LIVE is not set; router round-trip is opt-in";
	}

	const std::string procedure = "graft.invoke.live." + std::to_string(
		static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
	const std::string config = std::string(
		R"({"name":"CrossbarPlugin","host":"127.0.0.1","port":18080,"realm":"realm1","path":"/ws","rpcTimeoutMs":30000,"procedure":")")
		+ procedure + "\"}";

	CrossbarServer server;
	ASSERT_NO_THROW(server.configure(config.c_str(), EchoProcess));
	std::thread serverThread([&server] { server.start(); });
	struct JoinServer {
		CrossbarServer& server;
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
		TransportCrossbar transport("127.0.0.1", 18080, config);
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
