// Replace <Name> before saving this as communication-plugins/<id>/<Stem>/Transport<Name>.cpp.
// This file is a template, not a build input.
// The constructor and CreateTransport do not connect. The first SendCommand does.

#include "Transport<Name>.h"
#include "TransportPluginExports.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

using namespace Graftcode::Plugins::<Name>;

Transport<Name>::Transport<Name>(std::string host, unsigned short port, std::string configSource)
	: client_(std::make_unique<<Name>Client>(std::move(host), port, std::move(configSource)))
{
}

int Transport<Name>::Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion)
{
	(void)callingRuntimeNumber;
	(void)calledRuntimeNumber;
	(void)calledRuntimeVersion;
	return 0;
}

std::vector<byte> Transport<Name>::SendCommand(byte* messageByteArray, int32_t messageByteArrayLen)
{
	if (messageByteArray == nullptr || messageByteArrayLen <= 0) {
		throw std::runtime_error("invalid <Name> payload");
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
#define <NAME>_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define <NAME>_PLUGIN_EXPORT extern "C"
#endif

<NAME>_PLUGIN_EXPORT TransportPluginChannel* CreateTransport(const char* ipAddress, unsigned short port, const char* configSource, char** errorMessage)
{
	return Graftcode::Plugins::TransportAbi::CreateTransport(
		[&] {
			return new Transport<Name>(
				ipAddress != nullptr ? std::string(ipAddress) : std::string(""),
				port,
				configSource != nullptr ? std::string(configSource) : std::string(""));
		},
		errorMessage);
}

<NAME>_PLUGIN_EXPORT void DestroyTransport(TransportPluginChannel* channel)
{
	Graftcode::Plugins::TransportAbi::DestroyTransport(channel);
}

<NAME>_PLUGIN_EXPORT int32_t TransportSendCommand(TransportPluginChannel* channel, const unsigned char* message, int32_t messageLen, unsigned char** response, int32_t* responseLen)
{
	return Graftcode::Plugins::TransportAbi::SendCommand(channel, message, messageLen, response, responseLen);
}

<NAME>_PLUGIN_EXPORT void TransportFreeBuffer(void* buffer)
{
	Graftcode::Plugins::TransportAbi::FreeBuffer(buffer);
}
