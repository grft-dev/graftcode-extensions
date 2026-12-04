#include "TransportMosquitto.h"
#include "TransportPluginExports.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

using namespace Graftcode::Plugins::Mosquitto;

TransportMosquitto::TransportMosquitto(std::string host, unsigned short port, std::string configSource)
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
		config_.port = 1883;
	}
	if (config_.requestTopic.empty()) {
		config_.requestTopic = "graft/requests";
	}
	if (config_.replyTopic.empty()) {
		config_.replyTopic = "graft/replies";
	}
	if (config_.rpcTimeoutMs == 0) {
		config_.rpcTimeoutMs = 30000;
	}
	client_ = std::make_unique<MosquittoRpcClient>(config_);
}

int TransportMosquitto::Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion)
{
	(void)callingRuntimeNumber;
	(void)calledRuntimeNumber;
	(void)calledRuntimeVersion;
	return 0;
}

std::vector<byte> TransportMosquitto::SendCommand(byte* messageByteArray, int32_t messageByteArrayLen)
{
	if (messageByteArray == nullptr || messageByteArrayLen < 0) {
		throw std::runtime_error("invalid Mosquitto payload");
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
#define MOSQUITTO_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define MOSQUITTO_PLUGIN_EXPORT extern "C"
#endif

MOSQUITTO_PLUGIN_EXPORT TransportPluginChannel* CreateTransport(const char* ipAddress, unsigned short port, const char* configSource, char** errorMessage)
{
	return Graftcode::Plugins::TransportAbi::CreateTransport(
		[&] {
			return new TransportMosquitto(
				ipAddress != nullptr ? std::string(ipAddress) : std::string(""),
				port,
				configSource != nullptr ? std::string(configSource) : std::string(""));
		},
		errorMessage);
}

MOSQUITTO_PLUGIN_EXPORT void DestroyTransport(TransportPluginChannel* channel)
{
	Graftcode::Plugins::TransportAbi::DestroyTransport(channel);
}

MOSQUITTO_PLUGIN_EXPORT int32_t TransportSendCommand(TransportPluginChannel* channel, const unsigned char* message, int32_t messageLen, unsigned char** response, int32_t* responseLen)
{
	return Graftcode::Plugins::TransportAbi::SendCommand(channel, message, messageLen, response, responseLen);
}

MOSQUITTO_PLUGIN_EXPORT void TransportFreeBuffer(void* buffer)
{
	Graftcode::Plugins::TransportAbi::FreeBuffer(buffer);
}
