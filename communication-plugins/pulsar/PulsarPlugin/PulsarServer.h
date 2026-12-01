#pragma once

#include "IServer.h"
#include "PulsarClient.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

class PulsarServer : public GraftcodeGateway::IServer {
public:
    PulsarServer() = default;
    ~PulsarServer() override;

    void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
    void start() override;
    void stop() override;

private:
    void loop();

    ProcessMessageFn process_{nullptr};
    std::mutex processMutex_;
    Graftcode::Plugins::Pulsar::PulsarConfig cfg_;
    std::atomic<bool> running_{false};
    std::thread worker_;
};
