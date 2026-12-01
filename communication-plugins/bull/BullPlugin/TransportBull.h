#pragma once

#include "ITransport.h"
#include "BullClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Bull
{
	class TransportBull : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportBull(std::string host, unsigned short port, std::string configSource);
		~TransportBull() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		BullClientConfig config_;
		std::unique_ptr<BullRpcClient> client_;
	};
}
