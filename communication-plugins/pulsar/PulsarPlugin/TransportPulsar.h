#pragma once

#include "ITransport.h"
#include "PulsarClient.h"

#include <memory>

class TransportPulsar : public Hypertube::Native::Interfaces::ITransport {
public:
    TransportPulsar(const char* ipAddress, unsigned short port, const char* configJson);
    int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
    std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

private:
    std::unique_ptr<Graftcode::Plugins::Pulsar::PulsarClient> client_;
};
