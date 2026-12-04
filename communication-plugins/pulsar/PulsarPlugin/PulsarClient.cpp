#include "PulsarClient.h"

#include <nlohmann/json.hpp>
#include <pulsar/Client.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <random>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace Graftcode::Plugins::Pulsar {
namespace {

std::string makeUuidV4() {
    std::random_device rd;
    std::mt19937_64 gen(rd());
    std::uniform_int_distribution<std::uint64_t> dist;
    const std::uint64_t a = dist(gen);
    const std::uint64_t b = dist(gen);
    const std::uint64_t timeLow = a & 0xFFFFFFFFULL;
    const std::uint64_t timeMid = (a >> 32) & 0xFFFFULL;
    const std::uint64_t timeHi = ((a >> 48) & 0x0FFFULL) | 0x4000ULL;
    const std::uint64_t clockSeq = ((b >> 48) & 0x3FFFULL) | 0x8000ULL;
    const std::uint64_t node = b & 0xFFFFFFFFFFFFULL;

    std::ostringstream oss;
    oss << std::hex << std::setfill('0')
        << std::setw(8) << timeLow << '-'
        << std::setw(4) << timeMid << '-'
        << std::setw(4) << timeHi << '-'
        << std::setw(4) << clockSeq << '-'
        << std::setw(12) << node;
    return oss.str();
}

std::string serviceUrlFrom(const std::string& value) {
    if (value.find("://") != std::string::npos) {
        return value;
    }
    if (value.find(':') != std::string::npos) {
        return "pulsar://" + value;
    }
    return "pulsar://" + value + ":6650";
}

bool acceptedName(const std::string& name) {
    return name == "PulsarPlugin" || name == "libPulsarPlugin";
}

void assignString(const nlohmann::json& object, const char* key, std::string& destination) {
    if (!object.contains(key) || !object[key].is_string()) {
        return;
    }
    const std::string value = object[key].get<std::string>();
    if (!value.empty()) {
        destination = value;
    }
}

bool looksLikePlugin(const nlohmann::json& object) {
    if (!object.is_object()) {
        return false;
    }
    if (object.contains("name") && object["name"].is_string() &&
        acceptedName(object["name"].get<std::string>())) {
        return true;
    }
    return object.contains("serviceUrl") || object.contains("requestTopic") ||
           object.contains("replyTopic") || object.contains("queue") || object.contains("replyQueue");
}

const nlohmann::json* nestedPlugin(const nlohmann::json& object) {
    if (!object.contains("plugin") || !object["plugin"].is_object()) {
        return nullptr;
    }
    const nlohmann::json& plugin = object["plugin"];
    if (looksLikePlugin(plugin)) {
        return &plugin;
    }
    return nullptr;
}

const nlohmann::json* pluginObject(const nlohmann::json& root) {
    // The calling runtime wraps the plugin under configurations → package → plugin
    // and also puts its own name (the package key) and host ("plugin|...") on the
    // parent. A parent name is not the library name.
    if (root.contains("configurations") && root["configurations"].is_object()) {
        for (auto it = root["configurations"].begin(); it != root["configurations"].end(); ++it) {
            if (!it->is_object()) {
                continue;
            }
            if (const nlohmann::json* plugin = nestedPlugin(*it)) {
                return plugin;
            }
        }
    }
    if (const nlohmann::json* plugin = nestedPlugin(root)) {
        return plugin;
    }
    return &root;
}

void requireOk(pulsar::Result result, const std::string& action) {
    if (result != pulsar::ResultOk) {
        throw std::runtime_error(action + ": " + pulsar::strResult(result));
    }
}

pulsar::Message buildMessage(const unsigned char* data,
                             std::size_t len,
                             const std::string& correlationId,
                             const std::string& replyTo) {
    static const unsigned char kEmpty = 0;
    const void* payload = (data == nullptr || len == 0) ? static_cast<const void*>(&kEmpty) : data;
    const std::size_t size = (data == nullptr) ? 0 : len;
    pulsar::MessageBuilder builder;
    builder.setContent(payload, size);
    if (!correlationId.empty()) {
        builder.setProperty("correlation-id", correlationId);
    }
    if (!replyTo.empty()) {
        builder.setProperty("reply-to", replyTo);
    }
    return builder.build();
}

}  // namespace

struct PulsarClient::Connection {
    pulsar::Client client;
    pulsar::Producer producer;
    pulsar::Consumer consumer;

    Connection(const std::string& serviceUrl, int timeoutMs)
        : client(serviceUrl, clientOptions(timeoutMs)) {}

    static pulsar::ClientConfiguration clientOptions(int timeoutMs) {
        pulsar::ClientConfiguration options;
        const int seconds = timeoutMs > 0 ? std::max(1, timeoutMs / 1000) : 30;
        options.setOperationTimeoutSeconds(seconds);
        options.setConnectionTimeout(timeoutMs > 0 ? timeoutMs : 30000);
        return options;
    }
};

PulsarConfig ParsePulsarConfig(const char* configJson, bool requireName) {
    PulsarConfig config;
    if (configJson == nullptr || configJson[0] == '\0') {
        if (requireName) {
            throw std::runtime_error("Pulsar plugin name must be PulsarPlugin or libPulsarPlugin");
        }
        return config;
    }

    const auto root = nlohmann::json::parse(configJson);
    if (!root.is_object()) {
        throw std::runtime_error("Pulsar plugin config must be a JSON object");
    }
    const nlohmann::json& object = *pluginObject(root);

    assignString(object, "name", config.name);
    if (config.name.empty()) {
        config.name = "PulsarPlugin";
    } else if (requireName && !acceptedName(config.name)) {
        throw std::runtime_error("Pulsar plugin name must be PulsarPlugin or libPulsarPlugin");
    }

    if (object.contains("serviceUrl") && object["serviceUrl"].is_string() &&
        !object["serviceUrl"].get<std::string>().empty()) {
        config.serviceUrl = serviceUrlFrom(object["serviceUrl"].get<std::string>());
    } else if (object.contains("host") && object["host"].is_string() &&
               !object["host"].get<std::string>().empty()) {
        config.serviceUrl = serviceUrlFrom(object["host"].get<std::string>());
    }

    if (object.contains("requestTopic") && object["requestTopic"].is_string()) {
        assignString(object, "requestTopic", config.requestTopic);
    } else {
        assignString(object, "queue", config.requestTopic);
    }
    if (object.contains("replyTopic") && object["replyTopic"].is_string()) {
        assignString(object, "replyTopic", config.replyTopic);
    } else {
        assignString(object, "replyQueue", config.replyTopic);
    }

    if (object.contains("rpcTimeoutMs") && object["rpcTimeoutMs"].is_number()) {
        const int timeout = object["rpcTimeoutMs"].get<int>();
        if (timeout > 0) {
            config.rpcTimeoutMs = timeout;
        }
    }
    return config;
}

PulsarClient::PulsarClient(PulsarConfig cfg) : cfg_(std::move(cfg)), instanceId_(makeUuidV4()) {}

PulsarClient::~PulsarClient() {
    stopping_.store(true, std::memory_order_release);
    if (dispatcher_.joinable()) {
        dispatcher_.join();
    }
    pending_.Close("Pulsar client is shutting down");
    if (connection_) {
        try {
            connection_->consumer.unsubscribe();
        } catch (...) {
        }
        connection_->consumer.close();
        connection_->producer.close();
        connection_->client.close();
        connection_.reset();
    }
}

void PulsarClient::ensureStarted() {
    if (started_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(startMutex_);
    if (started_.load(std::memory_order_acquire)) {
        return;
    }

    connection_ = std::make_unique<Connection>(cfg_.serviceUrl, cfg_.rpcTimeoutMs);

    pulsar::ProducerConfiguration producerConfig;
    producerConfig.setBatchingEnabled(false);
    producerConfig.setBlockIfQueueFull(true);
    producerConfig.setSendTimeout(cfg_.rpcTimeoutMs);
    requireOk(connection_->client.createProducer(cfg_.requestTopic, producerConfig, connection_->producer),
              "Pulsar createProducer failed for '" + cfg_.requestTopic + "'");

    // A private subscription receives every reply, then the dispatcher keeps this client's id.
    pulsar::ConsumerConfiguration consumerConfig;
    consumerConfig.setConsumerType(pulsar::ConsumerExclusive);
    consumerConfig.setSubscriptionInitialPosition(pulsar::InitialPositionLatest);
    const std::string subscription = "graft-client-" + instanceId_;
    requireOk(connection_->client.subscribe(cfg_.replyTopic, subscription, consumerConfig, connection_->consumer),
              "Pulsar subscribe failed for '" + cfg_.replyTopic + "'");

    dispatcher_ = std::thread(&PulsarClient::dispatchReplies, this);
    started_.store(true, std::memory_order_release);
}

void PulsarClient::dispatchReplies() {
    while (!stopping_.load(std::memory_order_acquire)) {
        pulsar::Message message;
        const pulsar::Result result = connection_->consumer.receive(message, 200);
        if (result == pulsar::ResultTimeout) {
            continue;
        }
        if (result != pulsar::ResultOk) {
            continue;
        }

        if (message.hasProperty("correlation-id")) {
            const std::string correlationId = message.getProperty("correlation-id");
            std::vector<unsigned char> payload;
            if (message.getData() != nullptr && message.getLength() > 0) {
                const auto* bytes = static_cast<const unsigned char*>(message.getData());
                payload.assign(bytes, bytes + message.getLength());
            }
            pending_.Complete(correlationId, std::move(payload));
        }
        connection_->consumer.acknowledge(message);
    }
}

std::vector<unsigned char> PulsarClient::call(const unsigned char* data, std::size_t len) {
    if (data == nullptr && len > 0) {
        throw std::invalid_argument("PulsarClient::call: null data with non-zero length");
    }

    ensureStarted();

    const std::string correlationId = makeUuidV4();
    auto ticket = pending_.Register(correlationId);
    const pulsar::Message message = buildMessage(data, len, correlationId, cfg_.replyTopic);
    requireOk(connection_->producer.send(message),
              "Pulsar produce to '" + cfg_.requestTopic + "' failed");

    std::vector<unsigned char> response;
    if (!ticket.Wait(std::chrono::milliseconds(cfg_.rpcTimeoutMs), response)) {
        throw std::runtime_error("Pulsar RPC timed out after " + std::to_string(cfg_.rpcTimeoutMs) +
                                 " ms waiting for correlation-id=" + correlationId);
    }
    return response;
}

}  // namespace Graftcode::Plugins::Pulsar
