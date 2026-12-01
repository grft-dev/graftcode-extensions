#include "PulsarServer.h"

#include <pulsar/Client.h>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {

void logInfo(const std::string& message) {
    std::cout << "[PulsarServer][INFO] " << message << std::endl;
}

void logWarn(const std::string& message) {
    std::cout << "[PulsarServer][WARN] " << message << std::endl;
}

void requireOk(pulsar::Result result, const std::string& action) {
    if (result != pulsar::ResultOk) {
        throw std::runtime_error(action + ": " + pulsar::strResult(result));
    }
}

}  // namespace

PulsarServer::~PulsarServer() { stop(); }

void PulsarServer::configure(const char* jsonConfig, ProcessMessageFn processMessage) {
    if (processMessage == nullptr) {
        throw std::runtime_error("Pulsar processMessage callback is null");
    }
    auto config = Graftcode::Plugins::Pulsar::ParsePulsarConfig(jsonConfig, true);
    std::lock_guard<std::mutex> lock(processMutex_);
    process_ = processMessage;
    cfg_ = std::move(config);
}

void PulsarServer::start() {
    if (running_.exchange(true)) {
        return;
    }
    worker_ = std::thread([this] { loop(); });
}

void PulsarServer::stop() {
    if (!running_.exchange(false)) {
        if (worker_.joinable()) {
            worker_.join();
        }
        return;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
}

void PulsarServer::loop() {
    logInfo("starting consumer on topic='" + cfg_.requestTopic + "' serviceUrl='" + cfg_.serviceUrl + "'");

    while (running_) {
        try {
            pulsar::ClientConfiguration clientConfig;
            clientConfig.setOperationTimeoutSeconds(std::max(1, cfg_.rpcTimeoutMs / 1000));
            clientConfig.setConnectionTimeout(cfg_.rpcTimeoutMs);
            pulsar::Client client(cfg_.serviceUrl, clientConfig);

            pulsar::ProducerConfiguration producerConfig;
            producerConfig.setBatchingEnabled(false);
            producerConfig.setBlockIfQueueFull(true);
            producerConfig.setSendTimeout(cfg_.rpcTimeoutMs);
            pulsar::Producer producer;
            requireOk(client.createProducer(cfg_.replyTopic, producerConfig, producer),
                      "Pulsar reply producer failed for '" + cfg_.replyTopic + "'");

            // Shared subscription: several gateways compete for the same request topic.
            pulsar::ConsumerConfiguration consumerConfig;
            consumerConfig.setConsumerType(pulsar::ConsumerShared);
            consumerConfig.setSubscriptionInitialPosition(pulsar::InitialPositionEarliest);
            pulsar::Consumer consumer;
            requireOk(client.subscribe(cfg_.requestTopic, "graft-gateway", consumerConfig, consumer),
                      "Pulsar subscribe failed for '" + cfg_.requestTopic + "'");

            logInfo("Pulsar server loop connected");

            while (running_) {
                pulsar::Message message;
                const pulsar::Result received = consumer.receive(message, 200);
                if (received == pulsar::ResultTimeout) {
                    continue;
                }
                if (received != pulsar::ResultOk) {
                    logWarn(std::string("consume error: ") + pulsar::strResult(received));
                    continue;
                }

                ProcessMessageFn process = nullptr;
                std::string fallbackReply;
                {
                    std::lock_guard<std::mutex> lock(processMutex_);
                    process = process_;
                    fallbackReply = cfg_.replyTopic;
                }
                if (!process) {
                    logWarn("processMessage callback is not configured; skipping message");
                    consumer.acknowledge(message);
                    continue;
                }

                const std::string correlationId =
                    message.hasProperty("correlation-id") ? message.getProperty("correlation-id") : std::string();
                std::string replyTo =
                    message.hasProperty("reply-to") ? message.getProperty("reply-to") : std::string();
                if (replyTo.empty()) {
                    replyTo = fallbackReply;
                }

                std::vector<unsigned char> request;
                if (message.getData() != nullptr && message.getLength() > 0) {
                    const auto* bytes = static_cast<const unsigned char*>(message.getData());
                    request.assign(bytes, bytes + message.getLength());
                }

                std::vector<unsigned char> response;
                auto writeResponse = [](void* context, const byte* data, std::size_t size) {
                    auto* out = static_cast<std::vector<unsigned char>*>(context);
                    if (!out) {
                        return;
                    }
                    if (!data || size == 0) {
                        out->clear();
                        return;
                    }
                    out->assign(data, data + size);
                };

                const bool ok = process(request.data(), request.size(), writeResponse, &response);
                if (!ok) {
                    logWarn("processMessage returned false; not publishing reply");
                    consumer.acknowledge(message);
                    continue;
                }

                if (!replyTo.empty()) {
                    static const unsigned char kEmpty = 0;
                    const void* payload = response.empty() ? static_cast<const void*>(&kEmpty) : response.data();
                    pulsar::MessageBuilder builder;
                    builder.setContent(payload, response.size());
                    if (!correlationId.empty()) {
                        builder.setProperty("correlation-id", correlationId);
                    }
                    pulsar::Producer replyProducer;
                    pulsar::Producer* sender = &producer;
                    if (replyTo != fallbackReply) {
                        requireOk(client.createProducer(replyTo, producerConfig, replyProducer),
                                  "Pulsar reply producer failed for '" + replyTo + "'");
                        sender = &replyProducer;
                    }
                    const pulsar::Result sent = sender->send(builder.build());
                    if (sent != pulsar::ResultOk) {
                        logWarn(std::string("reply send failed: ") + pulsar::strResult(sent));
                        consumer.negativeAcknowledge(message);
                        continue;
                    }
                } else {
                    logWarn("no reply-to / replyTopic configured; dropping response");
                }
                consumer.acknowledge(message);
            }

            consumer.close();
            producer.close();
            client.close();
        } catch (const std::exception& ex) {
            logWarn(std::string("loop error: ") + ex.what());
        } catch (...) {
            logWarn("loop error: unknown");
        }

        if (running_) {
            logWarn("reconnecting in 2s...");
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }

    logInfo("stopped");
}
