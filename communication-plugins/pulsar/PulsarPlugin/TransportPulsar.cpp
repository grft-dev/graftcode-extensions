#include "TransportPulsar.h"
#include "PulsarServer.h"
#include "TransportPluginExports.h"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define PULSAR_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define PULSAR_PLUGIN_EXPORT extern "C"
#endif

TransportPulsar::TransportPulsar(const char*, unsigned short, const char* configJson)
    : client_(std::make_unique<Graftcode::Plugins::Pulsar::PulsarClient>(
          Graftcode::Plugins::Pulsar::ParsePulsarConfig(configJson, true))) {}

int TransportPulsar::Initialize(byte, byte, byte) { return 0; }

std::vector<byte> TransportPulsar::SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) {
    if (messageByteArray == nullptr || messageByteArrayLen < 0) {
        throw std::runtime_error("invalid Pulsar payload");
    }
    std::vector<byte> response = client_->call(
        messageByteArray, static_cast<std::size_t>(messageByteArrayLen));
    if (!response.empty() && response.front() == static_cast<byte>(255)) {
        throw std::runtime_error(std::string(response.begin() + 1, response.end()));
    }
    return response;
}

PULSAR_PLUGIN_EXPORT TransportPluginChannel* CreateTransport(
    const char* ipAddress, unsigned short port, const char* configSource, char** errorMessage) {
    return Graftcode::Plugins::TransportAbi::CreateTransport(
        [&] { return new TransportPulsar(ipAddress, port, configSource); }, errorMessage);
}

PULSAR_PLUGIN_EXPORT void DestroyTransport(TransportPluginChannel* channel) {
    Graftcode::Plugins::TransportAbi::DestroyTransport(channel);
}

PULSAR_PLUGIN_EXPORT int32_t TransportSendCommand(
    TransportPluginChannel* channel,
    const unsigned char* message,
    int32_t messageLen,
    unsigned char** response,
    int32_t* responseLen) {
    return Graftcode::Plugins::TransportAbi::SendCommand(channel, message, messageLen, response, responseLen);
}

PULSAR_PLUGIN_EXPORT void TransportFreeBuffer(void* buffer) {
    Graftcode::Plugins::TransportAbi::FreeBuffer(buffer);
}

PULSAR_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer() {
    return new PulsarServer();
}

PULSAR_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server) {
    delete server;
}
