#include "RocketmqServer.h"

#include <chrono>
#include <iostream>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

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
		constexpr const char* kGatewayGroup = "graft-gateway";

		void logInfo(const std::string& message)
		{
			std::cout << "[RocketmqServer][INFO] " << message << std::endl;
		}

		void logWarn(const std::string& message)
		{
			std::cout << "[RocketmqServer][WARN] " << message << std::endl;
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
				.withRequestTimeout(std::chrono::milliseconds(config.rpcTimeoutMs == 0 ? 30000 : config.rpcTimeoutMs))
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

		void publishReply(
			rocketmq::Producer& producer,
			const std::string& topic,
			const std::string& correlationId,
			const std::vector<unsigned char>& response)
		{
			std::unordered_map<std::string, std::string> properties;
			properties.emplace("correlation-id", correlationId);
			std::string body;
			if (!response.empty()) {
				body.assign(reinterpret_cast<const char*>(response.data()), response.size());
			}
			auto message = rocketmq::Message::newBuilder()
				.withTopic(topic)
				.withBody(std::move(body))
				.withProperties(std::move(properties))
				.build();
			std::error_code error;
			producer.send(std::move(message), error);
			if (error) {
				throw std::runtime_error("RocketMQ reply to '" + topic + "' failed: " + error.message());
			}
		}
	}

	RocketmqServer::~RocketmqServer()
	{
		stop();
	}

	bool RocketmqServer::grpcChannelOpen() const
	{
		return channelOpen_.load(std::memory_order_acquire);
	}

	void RocketmqServer::configure(const char* jsonConfig, ProcessMessageFn processMessage)
	{
		{
			std::lock_guard<std::mutex> lock(processMutex_);
			process_ = processMessage;
		}
		if (jsonConfig == nullptr) {
			return;
		}
		config_ = ParseRocketmqConfig(jsonConfig);
	}

	void RocketmqServer::start()
	{
		if (running_.exchange(true)) {
			return;
		}
		worker_ = std::thread([this] { loop(); });
	}

	void RocketmqServer::stop()
	{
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

	void RocketmqServer::loop()
	{
		const RocketmqConfig config = config_;
		logInfo("starting simple consumer topic='" + config.requestTopic + "' group=" + kGatewayGroup +
			" endpoint='" + config.endpoint + "'");

		while (running_.load(std::memory_order_acquire)) {
			std::optional<rocketmq::Producer> producer;
			std::optional<rocketmq::SimpleConsumer> consumer;
			try {
				initLogger();
				const rocketmq::Configuration configuration = makeConfiguration(config);
				producer = rocketmq::Producer::newBuilder()
					.withConfiguration(configuration)
					.withTopics({ config.requestTopic, config.replyTopic })
					.build();
				consumer = rocketmq::SimpleConsumer::newBuilder()
					.withGroup(kGatewayGroup)
					.withConfiguration(configuration)
					.subscribe(config.requestTopic, rocketmq::FilterExpression("*"))
					.withAwaitDuration(std::chrono::milliseconds(1000))
					.build();

				bool announced = false;
				while (running_.load(std::memory_order_acquire)) {
					std::error_code error;
					std::vector<rocketmq::MessageConstSharedPtr> messages;
					consumer->receive(8, std::chrono::seconds(60), error, messages);
					if (!announced) {
						channelOpen_.store(true, std::memory_order_release);
						announced = true;
						logInfo("gRPC channel open");
					}
					if (error && !isIdleReceive(error)) {
						logWarn(std::string("receive: ") + error.message());
						continue;
					}

					for (const auto& message : messages) {
						if (!message) {
							continue;
						}
						IServer::ProcessMessageFn process = nullptr;
						{
							std::lock_guard<std::mutex> lock(processMutex_);
							process = process_;
						}

						const std::string correlationId = propertyOf(*message, "correlation-id");
						std::string replyTo = propertyOf(*message, "reply-to");
						if (replyTo.empty()) {
							replyTo = config.replyTopic;
						}

						const std::string& body = message->body();
						std::vector<unsigned char> request(body.begin(), body.end());
						std::vector<unsigned char> response;
						auto writeResponse = [](void* context, const byte* data, std::size_t size) {
							auto* out = static_cast<std::vector<unsigned char>*>(context);
							if (out == nullptr) {
								return;
							}
							if (data == nullptr || size == 0) {
								out->clear();
								return;
							}
							out->assign(data, data + size);
						};

						bool ok = false;
						if (process != nullptr) {
							ok = process(request.data(), request.size(), writeResponse, &response);
						}
						else {
							logWarn("processMessage callback is not configured; skipping message");
						}

						if (ok && !replyTo.empty()) {
							publishReply(*producer, replyTo, correlationId, response);
						}
						else if (!ok) {
							logWarn("processMessage returned false; not publishing reply");
						}

						std::error_code ackError;
						consumer->ack(*message, ackError);
						if (ackError) {
							logWarn(std::string("ack failed: ") + ackError.message());
						}
					}
				}
			}
			catch (const std::exception& ex) {
				logWarn(std::string("loop error: ") + ex.what());
			}
			catch (...) {
				logWarn("loop error: unknown");
			}

			channelOpen_.store(false, std::memory_order_release);
			consumer.reset();
			producer.reset();
			if (running_.load(std::memory_order_acquire)) {
				logWarn("reconnecting in 2s");
				std::this_thread::sleep_for(std::chrono::seconds(2));
			}
		}
		channelOpen_.store(false, std::memory_order_release);
		logInfo("stopped");
	}
}

#if defined(_WIN32)
#define ROCKETMQ_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define ROCKETMQ_PLUGIN_EXPORT extern "C"
#endif

ROCKETMQ_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer()
{
	return new Graftcode::Plugins::Rocketmq::RocketmqServer();
}

ROCKETMQ_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server)
{
	delete server;
}
