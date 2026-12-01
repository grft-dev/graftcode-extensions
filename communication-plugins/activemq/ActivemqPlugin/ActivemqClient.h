#pragma once

#include "PendingReplies.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Graftcode::Plugins::Activemq
{
	struct ActivemqClientConfig
	{
		std::string name{ "ActivemqPlugin" };
		std::string host{ "localhost" };
		std::uint16_t port{ 61613 };
		std::string queue{ "graft.requests" };
		std::string user{ "admin" };
		std::string password{ "admin" };
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	// Queue names in config have no STOMP prefix. A value that already starts with '/' is kept.
	std::string StompDestination(const std::string& queue);

	struct StompFrame
	{
		std::string command;
		std::vector<std::pair<std::string, std::string>> headers;
		std::vector<unsigned char> body;

		const std::string* FindHeader(const std::string& name) const;
		std::string HeaderOrEmpty(const std::string& name) const;
		void SetHeader(const std::string& name, const std::string& value);
		std::vector<unsigned char> Encode() const;

		static std::string Escape(const std::string& value);
		static std::string Unescape(const std::string& value);
	};

	enum class StompDecodeKind
	{
		NeedMore,
		Heartbeat,
		Frame,
		Error
	};

	struct StompDecodeResult
	{
		StompDecodeKind kind{ StompDecodeKind::NeedMore };
		std::size_t consumed{ 0 };
		StompFrame frame;
		std::string error;
	};

	// STOMP 1.2 decoder. A content-length body may contain NUL bytes; the frame still ends with NUL.
	StompDecodeResult DecodeStomp(const unsigned char* data, std::size_t size);

	// One STOMP 1.2 TCP session. Writes are serialized. ReadFrame is single-threaded.
	class StompConnection
	{
	public:
		StompConnection();
		~StompConnection();

		StompConnection(const StompConnection&) = delete;
		StompConnection& operator=(const StompConnection&) = delete;

		void Connect(const ActivemqClientConfig& config);
		void Subscribe(const std::string& destination);
		void SendBytes(
			const std::string& destination,
			const std::vector<std::pair<std::string, std::string>>& extraHeaders,
			const unsigned char* body,
			std::size_t size);
		// Returns false on timeout or when Close was requested. Throws on a broken session.
		bool ReadFrame(StompFrame& frame, std::chrono::milliseconds timeout);
		void Close();

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};

	class ActivemqClient
	{
	public:
		ActivemqClient() = delete;

		// Missing or unreadable JSON leaves config unchanged. A parsed object overrides fields it contains.
		static void ApplyConfigSource(const std::string& configSource, ActivemqClientConfig& config);

		// Gateway --config object. Empty keys keep the defaults. Invalid JSON or ranges throw.
		static ActivemqClientConfig ParseServerConfig(const std::string& jsonSource);
	};

	// One connection, many concurrent Call invocations. Replies are matched by correlation-id.
	class ActivemqRpcClient
	{
	public:
		explicit ActivemqRpcClient(ActivemqClientConfig config);
		~ActivemqRpcClient();

		ActivemqRpcClient(const ActivemqRpcClient&) = delete;
		ActivemqRpcClient& operator=(const ActivemqRpcClient&) = delete;

		std::vector<unsigned char> Call(const unsigned char* payload, std::size_t payloadSize);

	private:
		class Link;

		std::shared_ptr<Link> CurrentLink();

		ActivemqClientConfig config_;
		Concurrency::PendingReplies pending_;
		std::mutex linkMutex_;
		std::shared_ptr<Link> link_;
	};
}
