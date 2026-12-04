#pragma once

#include "PendingReplies.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Wire {

struct ClientConfig {
    std::string name;
    std::string host;
    unsigned short port{ 0 };
    std::uint32_t rpcTimeoutMs{ 30000 };
    std::string requestDestination;
    std::string replyDestination;
};

bool IsPluginName(const std::string& name);

// configSource is JSON text or a path to a JSON file. An empty name stays
// empty; the caller fills "WirePlugin". ipAddress fills an empty host. port
// fills a port left 0. Does not connect.
ClientConfig LoadConfig(const std::string& ipAddress, unsigned short port, const std::string& configSource);

class WireClient {
public:
    WireClient(std::string host, unsigned short port, std::string configSource);
    ~WireClient();

    WireClient(const WireClient&) = delete;
    WireClient& operator=(const WireClient&) = delete;

    // Connects on the first call. Concurrent calls share one connection and
    // are matched by PendingReplies.
    std::vector<unsigned char> Call(const unsigned char* data, std::size_t size);

private:
    struct Session;

    void EnsureConnected();
    void Publish(const std::string& correlationId, const unsigned char* data, std::size_t size);
    void ReadLoop();

    ClientConfig config_;
    Concurrency::PendingReplies pending_;
    std::mutex connectMutex_;
    std::mutex writeMutex_;
    std::shared_ptr<Session> session_;
    std::atomic_bool stopping_{ false };
};

}
