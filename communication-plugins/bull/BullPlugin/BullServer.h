#pragma once

#include "IServer.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace Graftcode::Plugins::Bull {
	class BullServer : public GraftcodeGateway::IServer {
	public:
		BullServer() = default;
		~BullServer() override;

		void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
		void start() override;
		void stop() override;

	private:
		struct State;

		std::mutex stateMutex_;
		std::shared_ptr<State> state_;
		std::atomic_bool stopRequested_{ false };
	};
}
