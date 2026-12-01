#pragma once

#include "ActivemqClient.h"
#include "IServer.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace Graftcode::Plugins::Activemq
{
	class ActivemqServer : public GraftcodeGateway::IServer
	{
	public:
		ActivemqServer() = default;
		~ActivemqServer() override;

		void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
		void start() override;
		void stop() override;

		// True once SUBSCRIBE has been acknowledged. Used by the live test.
		bool WaitUntilConsuming(std::chrono::milliseconds timeout);

	private:
		void HandleMessage(const std::shared_ptr<StompConnection>& connection, const StompFrame& message);

		ActivemqClientConfig config_{};
		ProcessMessageFn process_{ nullptr };
		bool configured_{ false };
		std::atomic_bool stop_{ false };
		std::mutex stateMutex_;
		std::condition_variable consumingCv_;
		bool consuming_{ false };
		std::shared_ptr<StompConnection> active_;
		std::mutex logMutex_;
	};
}
