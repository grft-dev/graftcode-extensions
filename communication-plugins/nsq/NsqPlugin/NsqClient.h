#pragma once

#include "PendingReplies.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <vector>

typedef unsigned char byte;

namespace Graftcode::Plugins::Nsq
{
	inline constexpr std::uint16_t kDefaultPort = 4150;
	inline constexpr std::uint32_t kDefaultRpcTimeoutMs = 30000;
	inline constexpr const char* kDefaultRequestTopic = "graft_requests";
	inline constexpr const char* kGatewayChannel = "gg";
	inline constexpr const char* kClientChannel = "graft";
	inline constexpr const char* kReplyTopicPrefix = "graft_replies_";

	struct NsqClientConfig
	{
		std::string name{};
		std::string host{ "localhost" };
		std::uint16_t port{ kDefaultPort };
		std::string requestTopic{ kDefaultRequestTopic };
		std::uint32_t rpcTimeoutMs{ kDefaultRpcTimeoutMs };
	};

	// Message body is "correlation-id\nreply-topic\n" followed by raw graft bytes.
	// The payload may contain newlines and NUL bytes. Topic names have no dots.
	struct MessageEnvelope
	{
		std::string correlationId;
		std::string replyTopic;
		std::vector<byte> payload;
	};

	struct NsqFrame
	{
		std::uint32_t type{ 0 };
		std::vector<byte> data;
	};

	struct NsqMessage
	{
		std::string id;
		std::vector<byte> body;
	};

	// NSQ names are 1..64 bytes of [A-Za-z0-9_-]. Dots are rejected.
	void ValidateNsqName(const std::string& name, const char* what);

	std::vector<byte> ProtocolMagic();
	std::string BuildSubscribeCommand(const std::string& topic, const std::string& channel);
	std::string BuildReadyCommand(int count);
	std::string BuildFinishCommand(const std::string& messageId);
	std::string BuildNopCommand();
	std::vector<byte> BuildPubCommand(const std::string& topic, const std::vector<byte>& body);
	std::vector<byte> BuildMessageFrame(const std::string& messageId, const std::vector<byte>& body);

	// Returns 0 when more bytes are required. Throws when the size is illegal.
	std::size_t TryParseFrame(const byte* data, std::size_t size, NsqFrame& frame);
	NsqMessage ParseNsqMessage(const byte* data, std::size_t size);

	std::vector<byte> EncodeMessageBody(const MessageEnvelope& envelope);
	MessageEnvelope DecodeMessageBody(const byte* data, std::size_t size);

	// NOP goes out after the connection has been silent for half of rpcTimeoutMs.
	std::uint32_t NopSilenceMs(std::uint32_t rpcTimeoutMs);

	std::string MakeReplyTopic();

	bool IsPluginName(const std::string& name);

	void ApplyConfigSource(const std::string& configSource, NsqClientConfig& config);

	// One TCP connection to nsqd. Commands are written under a mutex.
	// A reader thread demuxes OK, errors, heartbeats, and messages.
	class NsqConnection
	{
	public:
		NsqConnection();
		~NsqConnection();

		NsqConnection(const NsqConnection&) = delete;
		NsqConnection& operator=(const NsqConnection&) = delete;

		void Connect(const std::string& host, std::uint16_t port, std::uint32_t rpcTimeoutMs);
		void Close();

		void Subscribe(const std::string& topic, const std::string& channel);
		void Ready(int count);
		void Finish(const std::string& messageId);
		void Publish(const std::string& topic, const std::vector<byte>& body);
		std::optional<NsqMessage> WaitMessage(std::chrono::milliseconds timeout);

	private:
		struct SocketState;
		struct CommandWait;

		void ShutdownUnlocked();
		void SendAll(const void* data, std::size_t size);
		void SendLine(const std::string& line);
		void SendBytes(const std::vector<byte>& bytes);
		std::shared_ptr<CommandWait> ArmCommand();
		void Disarm(const std::shared_ptr<CommandWait>& wait);
		void WaitForCommand(const std::shared_ptr<CommandWait>& wait);
		void FailClosed(const std::string& error);
		void NoteActivity();
		void ReaderLoop();
		void KeepaliveLoop();
		void HandleFrame(const NsqFrame& frame);

		std::unique_ptr<SocketState> socket_;
		std::mutex lifecycleMutex_;
		std::mutex writeMutex_;
		std::mutex commandMutex_;
		std::mutex stateMutex_;
		std::condition_variable commandCv_;
		std::condition_variable messageCv_;
		std::mutex keepaliveMutex_;
		std::condition_variable keepaliveCv_;
		std::thread reader_;
		std::thread keepalive_;
		std::atomic_bool stopping_{ true };
		std::atomic<std::int64_t> lastActivityMs_{ 0 };
		std::uint32_t rpcTimeoutMs_{ kDefaultRpcTimeoutMs };
		bool closed_{ true };
		std::string closedError_{ "NSQ: connection is closed" };
		std::shared_ptr<CommandWait> pending_;
		std::queue<NsqMessage> messages_;
		std::vector<byte> buffer_;
		std::size_t bufferOffset_{ 0 };
	};

	// Request/reply client. One connection, replies matched by correlation id.
	class NsqRpcClient
	{
	public:
		explicit NsqRpcClient(NsqClientConfig config);
		~NsqRpcClient();

		NsqRpcClient(const NsqRpcClient&) = delete;
		NsqRpcClient& operator=(const NsqRpcClient&) = delete;

		std::vector<byte> Call(const byte* payload, std::size_t payloadSize);

	private:
		void EnsureStarted();
		void ReadLoop();

		NsqClientConfig config_;
		std::string replyTopic_;
		NsqConnection connection_;
		Concurrency::PendingReplies pending_;
		std::mutex startMutex_;
		std::thread reader_;
		std::atomic_bool stopping_{ false };
		std::atomic_bool readerAlive_{ false };
	};
}
