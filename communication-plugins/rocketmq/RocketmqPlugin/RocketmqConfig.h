#pragma once

#include <cstdint>
#include <string>

namespace Graftcode::Plugins::Rocketmq
{
	struct RocketmqConfig
	{
		std::string endpoint{ "127.0.0.1:8081" };
		std::string requestTopic{ "graft-requests" };
		std::string replyTopic{ "graft-replies" };
		std::uint32_t rpcTimeoutMs{ 30000 };
		bool tls{ false };
		bool endpointFromJson{ false };
	};

	RocketmqConfig ParseRocketmqConfig(const std::string& configSource);
	void ApplyAbiEndpoint(RocketmqConfig& config, const std::string& host, unsigned short port);
}
