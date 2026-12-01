#pragma once

#include "IServer.h"
#include "ZeromqClient.h"

#include <atomic>
#include <mutex>

namespace Graftcode::Plugins::Zeromq
{
	class ZeromqServer : public GraftcodeGateway::IServer
	{
	public:
		ZeromqServer() = default;
		~ZeromqServer() override;

		void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
		void start() override;
		void stop() override;

	private:
		std::mutex stateMutex_;
		ZeromqClientConfig config_{};
		ProcessMessageFn processMessage_{ nullptr };
		bool configured_{ false };
		std::atomic_bool stopRequested_{ false };
	};
}
