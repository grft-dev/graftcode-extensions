#pragma once

#include "ITransport.h"
#include "MosquittoClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Mosquitto
{
	class TransportMosquitto : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportMosquitto(std::string host, unsigned short port, std::string configSource);
		~TransportMosquitto() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		MosquittoClientConfig config_;
		std::unique_ptr<MosquittoRpcClient> client_;
	};
}
