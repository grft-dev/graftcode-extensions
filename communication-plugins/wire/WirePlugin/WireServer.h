#pragma once

#include "IServer.h"

#include <atomic>
#include <memory>
#include <mutex>

namespace Graftcode::Plugins::Wire {

class WireServer : public GraftcodeGateway::IServer {
public:
    WireServer();
    ~WireServer() override;

    void configure(const char* jsonConfig, ProcessMessageFn processMessage) override;
    void start() override;
    void stop() override;

private:
    struct State;
    struct Run;

    void AcceptLoop(const std::shared_ptr<State>& state);

    std::mutex stateMutex_;
    std::shared_ptr<State> state_;
    std::unique_ptr<Run> run_;
    std::atomic_bool stopRequested_{ false };
};

}
