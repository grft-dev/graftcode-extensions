#pragma once

#include "IServer.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace Graftcode::Plugins::Nsq {
	class NsqServer : public GraftcodeGateway::IServer {
	public:
		NsqServer() = default;
		~NsqServer() override;

		void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
		void start() override;
		void stop() override;

		// True after SUB and RDY have succeeded on the current connection.
		bool IsReady() const;

	private:
		struct State;

		std::mutex stateMutex_;
		std::shared_ptr<State> state_;
		std::atomic_bool stopRequested_{ false };
		std::atomic_bool ready_{ false };
	};
}
