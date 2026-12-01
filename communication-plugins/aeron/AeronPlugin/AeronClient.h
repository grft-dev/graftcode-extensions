#pragma once

#include "AeronConfig.h"
#include "PendingReplies.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

typedef unsigned char byte;

namespace Graftcode::Plugins::Aeron
{
	class AeronRpcClient
	{
	public:
		explicit AeronRpcClient(AeronConfig config);
		~AeronRpcClient();

		AeronRpcClient(const AeronRpcClient&) = delete;
		AeronRpcClient& operator=(const AeronRpcClient&) = delete;

		std::vector<byte> Call(const byte* payload, std::size_t payloadSize);

	private:
		friend struct AeronClientPoll;

		void EnsureStarted();
		void PollLoop();
		void OnFragment(const std::uint8_t* data, std::size_t length);

		AeronConfig config_;
		Concurrency::PendingReplies pending_;
		std::mutex startMutex_;
		std::atomic_bool stopping_{ false };
		bool started_{ false };
		std::thread pollThread_;

		class Session;
		std::unique_ptr<Session> session_;
	};
}
