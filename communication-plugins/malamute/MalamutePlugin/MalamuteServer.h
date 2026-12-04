#pragma once

#include "IServer.h"
#include "MalamuteClient.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace Graftcode::Plugins::Malamute
{
	class MalamuteServer : public GraftcodeGateway::IServer
	{
	public:
		MalamuteServer() = default;
		~MalamuteServer() override;

		void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
		void start() override;
		void stop() override;

	private:
		void OnDeliver(MalamuteSession& session, const MalamuteMessage& message);

		std::mutex stateMutex_;
		MalamuteClientConfig config_{};
		ProcessMessageFn processMessage_{ nullptr };
		bool configured_{ false };
		std::atomic_bool stopRequested_{ false };
		std::shared_ptr<MalamuteSession> active_;
	};
}
