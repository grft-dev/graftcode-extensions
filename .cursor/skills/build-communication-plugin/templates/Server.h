#pragma once

// Replace <Name> before saving this as communication-plugins/<id>/<Stem>/<Name>Server.h.
// This file is a template, not a build input.

#include "IServer.h"

#include <atomic>
#include <memory>
#include <mutex>

namespace Graftcode::Plugins::<Name> {
	class <Name>Server : public GraftcodeGateway::IServer {
	public:
		<Name>Server() = default;
		~<Name>Server() override;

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
