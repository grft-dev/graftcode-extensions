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

namespace Graftcode::Plugins::Nats
{
	struct NatsClientConfig
	{
		std::string name{};
		std::string url{};
		std::string host{};
		std::uint16_t port{ 0 };
		std::string subject{};
		std::uint32_t rpcTimeoutMs{ 0 };
	};

	bool IsPluginName(const std::string& name);

	// Parses a JSON object or a path to one. fallbackHost and fallbackPort fill
	// host and port only when JSON (and its url) left them empty. port 0 means unset.
	NatsClientConfig LoadClientConfig(
		const std::string& fallbackHost,
		unsigned short fallbackPort,
		const std::string& configSource);

	enum class NatsFrameKind
	{
		NeedMore,
		Info,
		Ping,
		Pong,
		Ok,
		Err,
		Msg
	};

	struct NatsFrame
	{
		NatsFrameKind kind{ NatsFrameKind::NeedMore };
		std::size_t consumed{ 0 };
		std::string text{};
		std::string subject{};
		std::string sid{};
		std::string replyTo{};
		std::vector<byte> payload{};
		// HMSG status "NATS/1.0 503" — the broker has no subscriber for the request.
		bool noResponders{ false };
	};

	// One NATS operation. consumed is 0 until the header and, for MSG/HMSG, the body are buffered.
	NatsFrame DecodeNats(const byte* data, std::size_t size, std::size_t maxPayload);

	std::string EncodeConnect();
	std::string EncodeSub(const std::string& subject, const std::string& queueGroup, int sid);
	std::vector<byte> EncodePub(
		const std::string& subject,
		const std::string& replyTo,
		const byte* data,
		std::size_t size);

	// One plaintext TCP connection. Writes are serialized. One thread calls Read.
	class NatsConnection
	{
	public:
		NatsConnection();
		~NatsConnection();

		NatsConnection(const NatsConnection&) = delete;
		NatsConnection& operator=(const NatsConnection&) = delete;

		// TCP connect, read INFO, send CONNECT, then PING and wait for PONG.
		void Open(const std::string& host, std::uint16_t port);
		// queueGroup empty subscribes without a queue group. Non-empty joins that group.
		void Subscribe(const std::string& subject, const std::string& queueGroup);
		void Publish(const std::string& subject, const std::string& replyTo, const byte* data, std::size_t size);
		void SendPong();
		// PING and wait for PONG so the broker has applied the preceding SUB before the next PUB.
		void Flush(int timeoutMs);
		// nullopt on timeout. The socket stays open.
		std::optional<NatsFrame> Read(int timeoutMs);
		void Close();

	private:
		struct SocketState;

		void SendAll(const void* data, std::size_t size);
		void FailIfClosed(const std::string& what) const;

		std::unique_ptr<SocketState> socket_;
		std::mutex writeMutex_;
		std::string incoming_;
		std::size_t maxPayload_{ 1024 * 1024 };
		int nextSid_{ 1 };
	};

	// One connection. Replies are matched by the full inbox subject _INBOX.<instance>.<id>.
	class NatsRpcClient
	{
	public:
		NatsRpcClient(std::string fallbackHost, unsigned short fallbackPort, std::string configSource);
		~NatsRpcClient();

		NatsRpcClient(const NatsRpcClient&) = delete;
		NatsRpcClient& operator=(const NatsRpcClient&) = delete;

		std::vector<byte> Call(const byte* payload, std::size_t payloadSize);

	private:
		void EnsureStarted();
		void ReadLoop();

		NatsClientConfig config_;
		std::string inbox_;
		NatsConnection connection_;
		Concurrency::PendingReplies pending_;
		std::mutex startMutex_;
		std::thread reader_;
		std::atomic_bool readerAlive_{ false };
		std::atomic_bool stopping_{ false };
	};
}
