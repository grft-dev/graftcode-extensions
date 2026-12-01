#include "TransportBeanstalk.h"
#include "TransportPluginExports.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

using namespace Graftcode::Plugins::Beanstalk;

TransportBeanstalk::TransportBeanstalk(std::string host, unsigned short port, std::string configSource)
{
	if (!host.empty()) {
		config_.host = std::move(host);
	}
	if (port != 0) {
		config_.port = port;
	}
	ApplyConfigSource(configSource, config_);
	if (config_.host.empty()) {
		config_.host = "localhost";
	}
	if (config_.port == 0) {
		config_.port = 11300;
	}
	if (config_.tube.empty()) {
		config_.tube = "graft.requests";
	}
	if (config_.rpcTimeoutMs == 0) {
		config_.rpcTimeoutMs = 30000;
	}
	client_ = std::make_unique<BeanstalkRpcClient>(config_);
}

int TransportBeanstalk::Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion)
{
	(void)callingRuntimeNumber;
	(void)calledRuntimeNumber;
	(void)calledRuntimeVersion;
	return 0;
}

std::vector<byte> TransportBeanstalk::SendCommand(byte* messageByteArray, int32_t messageByteArrayLen)
{
	if (messageByteArray == nullptr || messageByteArrayLen < 0) {
		throw std::runtime_error("invalid Beanstalk payload");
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
#define BEANSTALK_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define BEANSTALK_PLUGIN_EXPORT extern "C"
#endif

BEANSTALK_PLUGIN_EXPORT TransportPluginChannel* CreateTransport(const char* ipAddress, unsigned short port, const char* configSource, char** errorMessage)
{
	return Graftcode::Plugins::TransportAbi::CreateTransport(
		[&] {
			return new TransportBeanstalk(
				ipAddress != nullptr ? std::string(ipAddress) : std::string(""),
				port,
				configSource != nullptr ? std::string(configSource) : std::string(""));
		},
		errorMessage);
}

BEANSTALK_PLUGIN_EXPORT void DestroyTransport(TransportPluginChannel* channel)
{
	Graftcode::Plugins::TransportAbi::DestroyTransport(channel);
}

BEANSTALK_PLUGIN_EXPORT int32_t TransportSendCommand(TransportPluginChannel* channel, const unsigned char* message, int32_t messageLen, unsigned char** response, int32_t* responseLen)
{
	return Graftcode::Plugins::TransportAbi::SendCommand(channel, message, messageLen, response, responseLen);
}

BEANSTALK_PLUGIN_EXPORT void TransportFreeBuffer(void* buffer)
{
	Graftcode::Plugins::TransportAbi::FreeBuffer(buffer);
}
