#pragma once

#include "ITransport.h"
#include "RocketmqClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Rocketmq
{
	class TransportRocketmq : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportRocketmq(std::string host, unsigned short port, std::string configSource);
		~TransportRocketmq() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		RocketmqConfig config_;
		std::unique_ptr<RocketmqClient> client_;
	};
}
