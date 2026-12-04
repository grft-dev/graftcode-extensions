#pragma once

#include "AeronConfig.h"
#include "IServer.h"

#include <atomic>
#include <memory>
#include <mutex>

namespace Graftcode::Plugins::Aeron
{
	class AeronServer : public GraftcodeGateway::IServer
	{
		friend struct AeronServerPoll;

	public:
		AeronServer();
		~AeronServer() override;

		void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
		void start() override;
		void stop() override;

	private:
		class Session;

		void OnFragment(const std::uint8_t* data, std::size_t length);

		AeronConfig config_;
		ProcessMessageFn process_{ nullptr };
		std::mutex configMutex_;
		std::atomic_bool stopRequested_{ false };
		std::atomic_bool running_{ false };
		std::unique_ptr<Session> session_;
	};
}
