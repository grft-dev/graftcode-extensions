#include "RocketmqClient.h"

#include "PendingReplies.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include "rocketmq/Configuration.h"
#include "rocketmq/CredentialsProvider.h"
#include "rocketmq/FilterExpression.h"
#include "rocketmq/Logger.h"
#include "rocketmq/Message.h"
#include "rocketmq/Producer.h"
#include "rocketmq/SimpleConsumer.h"

namespace Graftcode::Plugins::Rocketmq
{
	namespace
	{
		std::string makeId()
		{
			std::random_device device;
			std::mt19937 generator(device());
			std::uniform_int_distribution<int> dist(0, 15);
			static constexpr char kHex[] = "0123456789abcdef";
			std::string id(36, '0');
			for (std::size_t i = 0; i < id.size(); ++i) {
				if (i == 8 || i == 13 || i == 18 || i == 23) {
					id[i] = '-';
				}
				else {
					id[i] = kHex[dist(generator)];
				}
			}
			id[14] = '4';
			return id;
		}

		void initLogger()
		{
			static std::once_flag once;
			std::call_once(once, [] {
				auto& logger = rocketmq::getLogger();
				logger.setConsoleLevel(rocketmq::Level::Warn);
				logger.setLevel(rocketmq::Level::Info);
				logger.init();
			});
		}

		rocketmq::Configuration makeConfiguration(const RocketmqConfig& config)
		{
			auto credentials = std::make_shared<rocketmq::StaticCredentialsProvider>("", "");
			return rocketmq::Configuration::newBuilder()
				.withEndpoints(config.endpoint)
				.withCredentialsProvider(credentials)
				.withRequestTimeout(std::chrono::milliseconds(config.rpcTimeoutMs))
				.withSsl(config.tls)
				.build();
		}

		std::string propertyOf(const rocketmq::Message& message, const char* key)
		{
			const auto& properties = message.properties();
			const auto it = properties.find(key);
			if (it == properties.end()) {
				return {};
			}
			return it->second;
		}

		bool isIdleReceive(const std::error_code& error)
		{
			if (!error) {
				return false;
			}
			const std::string message = error.message();
			return message.find("DEADLINE") != std::string::npos
				|| message.find("deadline") != std::string::npos
				|| message.find("Timeout") != std::string::npos
				|| message.find("timeout") != std::string::npos
				|| message.find("no new message") != std::string::npos;
		}

		void publish(
			rocketmq::Producer& producer,
			std::mutex& sendMutex,
			const std::string& topic,
			const std::string& correlationId,
			const std::string& replyTo,
			const unsigned char* data,
			std::size_t len)
		{
		std::unordered_map<std::string, std::string> properties;
		properties.emplace("correlation-id", correlationId);
		properties.emplace("reply-to", replyTo);
		std::string body;
		if (data != nullptr && len > 0) {
			body.assign(reinterpret_cast<const char*>(data), len);
		}
		auto message = rocketmq::Message::newBuilder()
				.withTopic(topic)
				.withBody(body)
				.withProperties(std::move(properties))
				.build();

			std::error_code error;
			{
				std::lock_guard<std::mutex> lock(sendMutex);
				producer.send(std::move(message), error);
			}
			if (error) {
				throw std::runtime_error("RocketMQ publish to '" + topic + "' failed: " + error.message());
			}
		}
	}

	struct RocketmqClient::State
	{
		std::optional<rocketmq::Producer> producer;
		std::optional<rocketmq::SimpleConsumer> consumer;
		Concurrency::PendingReplies pending;
		std::thread dispatcher;
		std::mutex sendMutex;
		std::atomic<bool> started{ false };
		std::atomic<bool> stopping{ false };
		std::atomic<bool> subscribed{ false };
	};

	RocketmqClient::RocketmqClient(RocketmqConfig config)
		: config_(std::move(config))
	{
	}

	RocketmqClient::~RocketmqClient()
	{
		if (!state_) {
			return;
		}
		state_->stopping.store(true, std::memory_order_release);
		if (state_->dispatcher.joinable()) {
			state_->dispatcher.join();
		}
		state_->pending.Close("RocketMQ client is shutting down");
		state_->consumer.reset();
		state_->producer.reset();
	}

	void RocketmqClient::ensureStarted()
	{
		if (state_ && state_->started.load(std::memory_order_acquire)) {
			return;
		}
		std::lock_guard<std::mutex> lock(startMutex_);
		if (state_ && state_->started.load(std::memory_order_acquire)) {
			return;
		}

		initLogger();
		state_ = std::make_unique<State>();
		const std::string group = "graft-client-" + makeId();
		const rocketmq::Configuration configuration = makeConfiguration(config_);

		state_->producer = rocketmq::Producer::newBuilder()
			.withConfiguration(configuration)
			.withTopics({ config_.requestTopic, config_.replyTopic })
			.build();

		state_->consumer = rocketmq::SimpleConsumer::newBuilder()
			.withGroup(group)
			.withConfiguration(configuration)
			.subscribe(config_.replyTopic, rocketmq::FilterExpression("*"))
			.withAwaitDuration(std::chrono::milliseconds(1000))
			.build();

		state_->dispatcher = std::thread([this] {
			while (!state_->stopping.load(std::memory_order_acquire)) {
				std::error_code error;
				std::vector<rocketmq::MessageConstSharedPtr> messages;
				state_->consumer->receive(16, std::chrono::seconds(30), error, messages);
				state_->subscribed.store(true, std::memory_order_release);
				if (error && !isIdleReceive(error)) {
					continue;
				}
				for (const auto& message : messages) {
					if (!message) {
						continue;
					}
					const std::string correlationId = propertyOf(*message, "correlation-id");
					if (!correlationId.empty()) {
						const std::string& body = message->body();
						std::vector<unsigned char> payload(body.begin(), body.end());
						state_->pending.Complete(correlationId, std::move(payload));
					}
					std::error_code ackError;
					state_->consumer->ack(*message, ackError);
				}
			}
		});

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (!state_->subscribed.load(std::memory_order_acquire)) {
			if (std::chrono::steady_clock::now() >= deadline) {
				state_->stopping.store(true, std::memory_order_release);
				if (state_->dispatcher.joinable()) {
					state_->dispatcher.join();
				}
				state_.reset();
				throw std::runtime_error("RocketMQ reply consumer did not subscribe within 30s");
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		state_->started.store(true, std::memory_order_release);
	}

	std::vector<unsigned char> RocketmqClient::Call(const unsigned char* data, std::size_t len)
	{
		if (data == nullptr && len > 0) {
			throw std::invalid_argument("RocketMQ payload is null");
		}
		ensureStarted();

		const std::string correlationId = makeId();
		auto ticket = state_->pending.Register(correlationId);
		publish(
			*state_->producer,
			state_->sendMutex,
			config_.requestTopic,
			correlationId,
			config_.replyTopic,
			data,
			len);

		std::vector<unsigned char> response;
		if (!ticket.Wait(std::chrono::milliseconds(config_.rpcTimeoutMs), response)) {
			throw std::runtime_error(
				"RocketMQ RPC timed out after " + std::to_string(config_.rpcTimeoutMs) +
				" ms waiting for correlation-id=" + correlationId);
		}
		return response;
	}
}
