#pragma once

#include "ITransport.h"
#include "MalamuteClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Malamute
{
	class TransportMalamute : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportMalamute(std::string host, unsigned short port, std::string configSource);
		~TransportMalamute() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		MalamuteClientConfig config_;
		std::unique_ptr<MalamuteClient> client_;
	};
}
