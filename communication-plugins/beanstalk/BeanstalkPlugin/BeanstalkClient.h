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

namespace Graftcode::Plugins::Beanstalk
{
	struct BeanstalkClientConfig
	{
		std::string name{};
		std::string host{ "localhost" };
		std::uint16_t port{ 11300 };
		std::string tube{ "graft.requests" };
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	struct JobEnvelope
	{
		std::string correlationId;
		std::string replyTube;
		std::vector<byte> payload;
	};

	struct TubeJobCounts
	{
		int ready{ 0 };
		int reserved{ 0 };
		int delayed{ 0 };
		int buried{ 0 };
	};

	// Job body is "correlation-id\nreply-tube\n" followed by raw graft bytes.
	// The payload may contain newlines and NUL bytes.
	std::vector<byte> EncodeJobBody(const JobEnvelope& envelope);
	JobEnvelope DecodeJobBody(const byte* data, std::size_t size);

	// Beanstalk TTR is whole seconds. rpcTimeoutMs rounds up, with a floor of 1.
	std::uint32_t TtrSecondsFromTimeout(std::uint32_t rpcTimeoutMs);

	bool IsPluginName(const std::string& name);

	void ApplyConfigSource(const std::string& configSource, BeanstalkClientConfig& config);

	struct BeanstalkJob
	{
		std::uint64_t id{ 0 };
		std::vector<byte> body;
	};

	// One TCP connection. Every command takes the connection mutex.
	class BeanstalkConnection
	{
	public:
		BeanstalkConnection();
		~BeanstalkConnection();

		BeanstalkConnection(const BeanstalkConnection&) = delete;
		BeanstalkConnection& operator=(const BeanstalkConnection&) = delete;

		void Connect(const std::string& host, std::uint16_t port);
		void Close();

		void Use(const std::string& tube);
		std::uint64_t Put(std::uint32_t priority, std::uint32_t delaySeconds, std::uint32_t ttrSeconds, const std::vector<byte>& body);
		std::uint64_t PutOnTube(const std::string& tube, std::uint32_t priority, std::uint32_t delaySeconds, std::uint32_t ttrSeconds, const std::vector<byte>& body);
		std::uint32_t Watch(const std::string& tube);
		// Returns false when the server answers NOT_IGNORED (the last watched tube).
		bool Ignore(const std::string& tube);
		std::optional<BeanstalkJob> ReserveWithTimeout(int timeoutSeconds);
		void Delete(std::uint64_t id);
		void Release(std::uint64_t id, std::uint32_t priority, std::uint32_t delaySeconds);
		TubeJobCounts StatsTube(const std::string& tube);

	private:
		struct SocketState;

		void EnsureOpen();
		void SendAll(const void* data, std::size_t size);
		std::string ReadLine();
		void ReadExact(void* destination, std::size_t size);
		void DiscardCrlf();
		std::vector<byte> ReadCountedBody(const std::string& statusLine);
		std::string ExchangeLine(const std::string& command);

		std::unique_ptr<SocketState> socket_;
		std::recursive_mutex commandMutex_;
		std::string incoming_;
	};

	// Request/reply client. One connection, replies matched by correlation id.
	class BeanstalkRpcClient
	{
	public:
		explicit BeanstalkRpcClient(BeanstalkClientConfig config);
		~BeanstalkRpcClient();

		BeanstalkRpcClient(const BeanstalkRpcClient&) = delete;
		BeanstalkRpcClient& operator=(const BeanstalkRpcClient&) = delete;

		std::vector<byte> Call(const byte* payload, std::size_t payloadSize);

	private:
		void EnsureStarted();
		void ReadLoop();

		BeanstalkClientConfig config_;
		std::string replyTube_;
		BeanstalkConnection connection_;
		Concurrency::PendingReplies pending_;
		std::mutex startMutex_;
		std::thread reader_;
		std::atomic_bool stopping_{ false };
		std::atomic_bool readerAlive_{ false };
	};
}
