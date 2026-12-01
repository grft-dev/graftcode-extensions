#pragma once

#include <cstdint>
#include <string>

namespace Graftcode::Plugins::Aeron
{
	struct AeronConfig
	{
		std::string name;
		std::string endpoint{ "localhost:40123" };
		std::string replyEndpoint{ "localhost:40124" };
		std::int32_t requestStream{ 1001 };
		std::int32_t replyStream{ 1002 };
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	// Client config. Empty source keeps defaults. A JSON object or a path to one overrides fields.
	// host and port, when port is not 0, set endpoint before the JSON object is applied.
	void ApplyClientConfig(
		const std::string& configSource,
		const std::string& host,
		unsigned short port,
		AeronConfig& config);

	// Gateway config. name is required. replyEndpoint is ignored: the server reads it from the frame.
	void ApplyServerConfig(const std::string& jsonSource, AeronConfig& config);

	std::string ChannelForEndpoint(const std::string& endpoint);
}
