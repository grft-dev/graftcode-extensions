#include "TransportRocketmq.h"
#include "TransportPluginExports.h"

#include <stdexcept>
#include <string>
#include <utility>

using namespace Graftcode::Plugins::Rocketmq;

TransportRocketmq::TransportRocketmq(std::string host, unsigned short port, std::string configSource)
{
	config_ = ParseRocketmqConfig(configSource);
	ApplyAbiEndpoint(config_, host, port);
	client_ = std::make_unique<RocketmqClient>(config_);
}

int TransportRocketmq::Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion)
{
	(void)callingRuntimeNumber;
	(void)calledRuntimeNumber;
	(void)calledRuntimeVersion;
	return 0;
}

std::vector<byte> TransportRocketmq::SendCommand(byte* messageByteArray, int32_t messageByteArrayLen)
{
	if (messageByteArray == nullptr || messageByteArrayLen < 0) {
		throw std::runtime_error("invalid RocketMQ payload");
	}

	std::vector<byte> responsePayload = client_->Call(
		messageByteArray,
		static_cast<std::size_t>(messageByteArrayLen));

	if (!responsePayload.empty() && responsePayload[0] == static_cast<byte>(255)) {
		const std::string errorMessage(responsePayload.begin() + 1, responsePayload.end());
		throw std::runtime_error(errorMessage);
	}
	return responsePayload;
}

#if defined(_WIN32)
#define ROCKETMQ_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define ROCKETMQ_PLUGIN_EXPORT extern "C"
#endif

ROCKETMQ_PLUGIN_EXPORT TransportPluginChannel* CreateTransport(const char* ipAddress, unsigned short port, const char* configSource, char** errorMessage)
{
	return Graftcode::Plugins::TransportAbi::CreateTransport(
		[&] {
			return new TransportRocketmq(
				ipAddress != nullptr ? std::string(ipAddress) : std::string(""),
				port,
				configSource != nullptr ? std::string(configSource) : std::string(""));
		},
		errorMessage);
}

ROCKETMQ_PLUGIN_EXPORT void DestroyTransport(TransportPluginChannel* channel)
{
	Graftcode::Plugins::TransportAbi::DestroyTransport(channel);
}

ROCKETMQ_PLUGIN_EXPORT int32_t TransportSendCommand(TransportPluginChannel* channel, const unsigned char* message, int32_t messageLen, unsigned char** response, int32_t* responseLen)
{
	return Graftcode::Plugins::TransportAbi::SendCommand(channel, message, messageLen, response, responseLen);
}

ROCKETMQ_PLUGIN_EXPORT void TransportFreeBuffer(void* buffer)
{
	Graftcode::Plugins::TransportAbi::FreeBuffer(buffer);
}
