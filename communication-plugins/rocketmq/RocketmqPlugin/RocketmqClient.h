#pragma once

#include "RocketmqConfig.h"

#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

namespace Graftcode::Plugins::Rocketmq
{
	// Request/reply over RocketMQ 5.x. Call may run concurrently. One simple
	// consumer (unique group per instance) matches replies by correlation-id.
	class RocketmqClient
	{
	public:
		explicit RocketmqClient(RocketmqConfig config);
		~RocketmqClient();

		RocketmqClient(const RocketmqClient&) = delete;
		RocketmqClient& operator=(const RocketmqClient&) = delete;

		std::vector<unsigned char> Call(const unsigned char* data, std::size_t len);

	private:
		struct State;

		void ensureStarted();

		RocketmqConfig config_;
		std::mutex startMutex_;
		std::unique_ptr<State> state_;
	};
}
