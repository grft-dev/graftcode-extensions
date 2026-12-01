#pragma once

#include "CrossbarClient.h"
#include "ITransport.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Crossbar
{
	class TransportCrossbar : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportCrossbar(std::string host, unsigned short port, std::string configSource);
		~TransportCrossbar() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		CrossbarClientConfig config_;
		std::unique_ptr<CrossbarRpcClient> client_;
	};
}
