#pragma once

#include "ITransport.h"
#include "NsqClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Nsq
{
	class TransportNsq : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportNsq(std::string host, unsigned short port, std::string configSource);
		~TransportNsq() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		NsqClientConfig config_;
		std::unique_ptr<NsqRpcClient> client_;
	};
}
