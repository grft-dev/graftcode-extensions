#pragma once

#include "AeronClient.h"
#include "ITransport.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Aeron
{
	class TransportAeron : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportAeron(std::string host, unsigned short port, std::string configSource);
		~TransportAeron() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		AeronConfig config_;
		std::unique_ptr<AeronRpcClient> client_;
	};
}
