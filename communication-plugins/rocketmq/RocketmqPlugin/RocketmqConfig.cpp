#include "RocketmqConfig.h"

#include <nlohmann/json.hpp>

namespace Graftcode::Plugins::Rocketmq
{
	namespace
	{
		std::string optionalString(const nlohmann::json& node, const char* key, const std::string& fallback, bool* present)
		{
			const auto it = node.find(key);
			if (it != node.end() && it->is_string()) {
				if (present != nullptr) {
					*present = true;
				}
				return it->get<std::string>();
			}
			return fallback;
		}
	}

	RocketmqConfig ParseRocketmqConfig(const std::string& configSource)
	{
		RocketmqConfig config;
		if (configSource.empty()) {
			return config;
		}

		const auto node = nlohmann::json::parse(configSource, nullptr, false);
		if (node.is_discarded() || !node.is_object()) {
			return config;
		}

		config.endpoint = optionalString(node, "endpoint", config.endpoint, &config.endpointFromJson);
		config.requestTopic = optionalString(node, "requestTopic", config.requestTopic, nullptr);
		config.requestTopic = optionalString(node, "queue", config.requestTopic, nullptr);
		config.replyTopic = optionalString(node, "replyTopic", config.replyTopic, nullptr);
		config.replyTopic = optionalString(node, "replyQueue", config.replyTopic, nullptr);

		const auto timeout = node.find("rpcTimeoutMs");
		if (timeout != node.end() && timeout->is_number_unsigned()) {
			config.rpcTimeoutMs = timeout->get<std::uint32_t>();
		}
		else if (timeout != node.end() && timeout->is_number_integer()) {
			const auto value = timeout->get<int>();
			if (value > 0) {
				config.rpcTimeoutMs = static_cast<std::uint32_t>(value);
			}
		}

		const auto tls = node.find("tls");
		if (tls != node.end() && tls->is_boolean()) {
			config.tls = tls->get<bool>();
		}

		if (config.endpoint.empty()) {
			config.endpoint = "127.0.0.1:8081";
		}
		if (config.requestTopic.empty()) {
			config.requestTopic = "graft-requests";
		}
		if (config.replyTopic.empty()) {
			config.replyTopic = "graft-replies";
		}
		if (config.rpcTimeoutMs == 0) {
			config.rpcTimeoutMs = 30000;
		}
		return config;
	}

	void ApplyAbiEndpoint(RocketmqConfig& config, const std::string& host, unsigned short port)
	{
		if (config.endpointFromJson || host.empty() || port == 0) {
			return;
		}
		config.endpoint = host + ":" + std::to_string(port);
	}
}
