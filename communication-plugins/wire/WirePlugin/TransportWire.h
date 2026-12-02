#pragma once

#include "ITransport.h"
#include "WireClient.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Wire {

class TransportWire : public Hypertube::Native::Interfaces::ITransport {
public:
    TransportWire(std::string host, unsigned short port, std::string configSource);
    ~TransportWire() override = default;

    int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
    std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

private:
    std::unique_ptr<WireClient> client_;
};

}
