#pragma once

#include "PendingReplies.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Zeromq
{
	struct ZeromqClientConfig
	{
		std::string name{};
		std::string host{ "localhost" };
		std::uint16_t port{ 5555 };
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	bool IsPluginName(const std::string& name);
	void ApplyConfigSource(const std::string& configSource, ZeromqClientConfig& config);

	// One DEALER socket. The I/O thread owns it. Call may run concurrently.
	class ZeromqClient
	{
	public:
		explicit ZeromqClient(ZeromqClientConfig config);
		~ZeromqClient();

		ZeromqClient(const ZeromqClient&) = delete;
		ZeromqClient& operator=(const ZeromqClient&) = delete;

		std::vector<unsigned char> Call(const unsigned char* payload, std::size_t payloadSize);

	private:
		class Session;

		std::shared_ptr<Session> EnsureSession();

		ZeromqClientConfig config_;
		Concurrency::PendingReplies pending_;
		std::mutex sessionMutex_;
		std::shared_ptr<Session> session_;
	};
}
