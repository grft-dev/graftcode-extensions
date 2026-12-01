#pragma once

#include "ITransport.h"
#include "ZeromqClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Zeromq
{
	class TransportZeromq : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportZeromq(std::string host, unsigned short port, std::string configSource);
		~TransportZeromq() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		ZeromqClientConfig config_;
		std::unique_ptr<ZeromqClient> client_;
	};
}
