#pragma once

#include "PendingReplies.h"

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

namespace Graftcode::Plugins::Bull
{
	struct BullClientConfig
	{
		std::string name{};
		std::string host{ "localhost" };
		std::uint16_t port{ 6379 };
		std::string requestQueue{ "graft.requests" };
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	// Body is "correlation-id\nreply-list\n" followed by raw graft bytes.
	// The payload may contain newlines and NUL bytes. The reply list is the Redis key.
	struct BullEnvelope
	{
		std::string correlationId;
		std::string replyList;
		std::vector<byte> payload;
	};

	struct BullPop
	{
		std::string key;
		std::vector<byte> value;
	};

	std::vector<byte> EncodeEnvelope(const BullEnvelope& envelope);
	BullEnvelope DecodeEnvelope(const byte* data, std::size_t size);

	// Redis key for a Bull wait list. The queue name is not a Redis key by itself.
	std::string WaitListName(const std::string& queue);

	// BLPOP takes whole seconds and treats 0 as "wait forever".
	// Truncate rpcTimeoutMs; a zero result becomes 1. An unset timeout is 30000 ms (30 s).
	std::uint32_t BlpopSecondsFromTimeout(std::uint32_t rpcTimeoutMs);

	bool IsPluginName(const std::string& name);

	void ApplyConfigSource(const std::string& configSource, BullClientConfig& config);

	// One TCP connection speaking RESP2. Every command takes the connection mutex.
	// BLPOP blocks this connection, so a caller that also pushes uses a second connection.
	class BullConnection
	{
	public:
		BullConnection();
		~BullConnection();

		BullConnection(const BullConnection&) = delete;
		BullConnection& operator=(const BullConnection&) = delete;

		void Connect(const std::string& host, std::uint16_t port);
		void Close();
		bool IsOpen() const;

		std::int64_t RPush(const std::string& key, const std::vector<byte>& value);
		// timeoutSeconds must be >= 1. Returns nullopt when Redis answers a null array.
		std::optional<BullPop> BlPop(const std::string& key, std::uint32_t timeoutSeconds);

	private:
		struct SocketState;

		void EnsureOpen();
		void SendAll(const void* data, std::size_t size);
		void SetRecvTimeoutMs(std::uint32_t timeoutMs);
		char ReadByte();
		std::string ReadLine();
		void ReadExact(void* destination, std::size_t size);
		void SendParts(const void* const* data, const std::size_t* sizes, std::size_t count);

		struct RespValue;
		RespValue ReadValue();

		std::unique_ptr<SocketState> socket_;
		std::recursive_mutex commandMutex_;
		std::string incoming_;
	};

	// Request/reply client. Pushes on one connection and pops replies on another.
	class BullRpcClient
	{
	public:
		explicit BullRpcClient(BullClientConfig config);
		~BullRpcClient();

		BullRpcClient(const BullRpcClient&) = delete;
		BullRpcClient& operator=(const BullRpcClient&) = delete;

		std::vector<byte> Call(const byte* payload, std::size_t payloadSize);

	private:
		void EnsureStarted();
		void ReadLoop();

		BullClientConfig config_;
		std::string replyList_;
		BullConnection commands_;
		BullConnection replies_;
		Concurrency::PendingReplies pending_;
		std::mutex startMutex_;
		std::thread reader_;
		std::atomic_bool stopping_{ false };
		std::atomic_bool readerAlive_{ false };
	};
}
