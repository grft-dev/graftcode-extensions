#pragma once

#include "IServer.h"
#include "RocketmqConfig.h"

#include <atomic>
#include <mutex>
#include <thread>

namespace Graftcode::Plugins::Rocketmq
{
	class RocketmqServer : public GraftcodeGateway::IServer
	{
	public:
		RocketmqServer() = default;
		~RocketmqServer() override;

		void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
		void start() override;
		void stop() override;

		// True only after start() has built the gRPC producer and simple consumer.
		bool grpcChannelOpen() const;

	private:
		void loop();

		RocketmqConfig config_{};
		std::mutex processMutex_;
		ProcessMessageFn process_{ nullptr };
		std::atomic<bool> running_{ false };
		std::atomic<bool> channelOpen_{ false };
		std::thread worker_;
	};
}
