#pragma once

#include "PendingReplies.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Graftcode::Plugins::Pulsar {

struct PulsarConfig {
    std::string name;
    std::string serviceUrl = "pulsar://localhost:6650";
    std::string requestTopic = "persistent://public/default/graft-requests";
    std::string replyTopic = "persistent://public/default/graft-replies";
    int rpcTimeoutMs = 30000;
};

// requireName rejects a missing or unexpected "name".
PulsarConfig ParsePulsarConfig(const char* configJson, bool requireName);

// Client-side RPC: produce to requestTopic, consume the correlated reply.
// call() may run concurrently; one consumer thread dispatches replies by correlation id.
class PulsarClient {
public:
    explicit PulsarClient(PulsarConfig cfg);
    ~PulsarClient();

    PulsarClient(const PulsarClient&) = delete;
    PulsarClient& operator=(const PulsarClient&) = delete;

    std::vector<unsigned char> call(const unsigned char* data, std::size_t len);

private:
    struct Connection;

    void ensureStarted();
    void dispatchReplies();

    PulsarConfig cfg_;
    std::string instanceId_;
    Graftcode::Plugins::Concurrency::PendingReplies pending_;
    std::unique_ptr<Connection> connection_;
    std::thread dispatcher_;
    std::mutex startMutex_;
    std::atomic<bool> started_{false};
    std::atomic<bool> stopping_{false};
};

}  // namespace Graftcode::Plugins::Pulsar
