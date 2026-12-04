#pragma once

#include "ActivemqClient.h"
#include "ITransport.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Activemq
{
	class TransportActivemq : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportActivemq(std::string host, unsigned short port, std::string configSource);
		~TransportActivemq() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		ActivemqClientConfig config_;
		std::unique_ptr<ActivemqRpcClient> client_;
	};
}
