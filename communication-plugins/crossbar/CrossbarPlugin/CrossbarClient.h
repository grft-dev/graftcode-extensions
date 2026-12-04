#pragma once

#include "PendingReplies.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

typedef unsigned char byte;

namespace Graftcode::Plugins::Crossbar
{
	struct CrossbarClientConfig
	{
		std::string name{};
		std::string host{ "localhost" };
		std::uint16_t port{ 8080 };
		std::string realm{ "realm1" };
		std::string procedure{ "graft.invoke" };
		std::string path{ "/ws" };
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	bool IsPluginName(const std::string& name);
	void ApplyConfigSource(const std::string& configSource, CrossbarClientConfig& config);
	std::string NormalizePath(const std::string& path);

	std::string Base64Encode(const byte* data, std::size_t size);
	std::vector<byte> Base64Decode(const std::string& text);

	// RFC 6455 accept value for a Sec-WebSocket-Key.
	std::string WebSocketAcceptKey(const std::string& secWebSocketKey);

	// One WebSocket connection. Text frames are masked on send. ReadText handles ping.
	class WampConnection
	{
	public:
		WampConnection();
		~WampConnection();

		WampConnection(const WampConnection&) = delete;
		WampConnection& operator=(const WampConnection&) = delete;

		void Connect(const std::string& host, std::uint16_t port, const std::string& path);
		void Close();
		void SendText(const std::string& text);
		// nullopt when the timeout elapses before a complete text message.
		std::optional<std::string> ReadText(int timeoutMs);

	private:
		struct SocketState;

		void SendFrame(unsigned char opcode, const unsigned char* data, std::size_t size);

		std::unique_ptr<SocketState> socket_;
		std::mutex sendMutex_;
		std::vector<unsigned char> incoming_;
		std::string fragment_;
		int fragmentOpcode_{ -1 };
	};

	struct WampMessage
	{
		int type{ 0 };
		nlohmann::json message;
	};

	WampMessage ParseWampMessage(const std::string& text);
	std::uint64_t WampIdAt(const nlohmann::json& message, std::size_t index);
	std::string DescribeWampError(const nlohmann::json& message);
	std::vector<byte> PayloadFromKwargs(const nlohmann::json& message, std::size_t kwargsIndex);

	void SendHello(WampConnection& connection, const std::string& realm, const std::string& role);
	void ExpectWelcome(WampConnection& connection, int timeoutMs);
	void SendRegister(WampConnection& connection, std::uint64_t requestId, const std::string& procedure);
	std::uint64_t ExpectRegistered(WampConnection& connection, std::uint64_t requestId, int timeoutMs);
	void SendCall(WampConnection& connection, std::uint64_t requestId, const std::string& procedure, const byte* payload, std::size_t payloadSize);
	void SendYield(WampConnection& connection, std::uint64_t requestId, const std::vector<byte>& payload);
	void SendInvocationError(WampConnection& connection, std::uint64_t requestId, const std::string& error);

	// Request/reply caller. One WebSocket, replies matched by WAMP request id.
	class CrossbarRpcClient
	{
	public:
		explicit CrossbarRpcClient(CrossbarClientConfig config);
		~CrossbarRpcClient();

		CrossbarRpcClient(const CrossbarRpcClient&) = delete;
		CrossbarRpcClient& operator=(const CrossbarRpcClient&) = delete;

		std::vector<byte> Call(const byte* payload, std::size_t payloadSize);

	private:
		void EnsureStarted();
		void ReadLoop();

		CrossbarClientConfig config_;
		WampConnection connection_;
		Concurrency::PendingReplies pending_;
		std::mutex startMutex_;
		std::thread reader_;
		std::atomic_bool stopping_{ false };
		std::atomic_bool readerAlive_{ false };
		std::atomic<std::uint64_t> nextRequestId_{ 1 };
	};
}
