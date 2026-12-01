#pragma once

#include "ITransport.h"
#include "NatsClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Nats
{
	class TransportNats : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportNats(std::string host, unsigned short port, std::string configSource);
		~TransportNats() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		std::unique_ptr<NatsRpcClient> client_;
	};
}
