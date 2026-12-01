#pragma once

#include "ITransport.h"
#include "BeanstalkClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Beanstalk
{
	class TransportBeanstalk : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		TransportBeanstalk(std::string host, unsigned short port, std::string configSource);
		~TransportBeanstalk() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		BeanstalkClientConfig config_;
		std::unique_ptr<BeanstalkRpcClient> client_;
	};
}
