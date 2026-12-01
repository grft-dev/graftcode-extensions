#include "NatsServer.h"

#include "NatsClient.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Nats;

namespace {
	// Gateways on one subject share this queue group, so one of them gets each request.
	constexpr const char* kQueueGroup = "graft";

	std::mutex g_logMutex;

	void logInfo(const std::string& message) {
		std::lock_guard<std::mutex> lock(g_logMutex);
		std::cout << "[INFO] " << message << std::endl;
	}

	void logWarn(const std::string& message) {
		std::lock_guard<std::mutex> lock(g_logMutex);
		std::cout << "[WARN] " << message << std::endl;
	}

	void logDebug(const std::string& message) {
		std::lock_guard<std::mutex> lock(g_logMutex);
		std::cout << "[DEBUG] " << message << std::endl;
	}

	void writeResponse(void* context, const byte* data, std::size_t size) {
		auto* out = static_cast<std::vector<byte>*>(context);
		if (out == nullptr) {
			return;
		}
		if (data == nullptr || size == 0) {
			out->clear();
			return;
		}
		out->assign(data, data + size);
	}

	void HandleMessage(NatsConnection& connection, const NatsFrame& message, IServer::ProcessMessageFn processMessage) {
		if (message.replyTo.empty()) {
			logWarn("NATS consumer: request has no reply-to; one-way is not supported");
			return;
		}

		std::vector<byte> response;
		bool ok = false;
		try {
			if (processMessage == nullptr) {
				throw std::runtime_error("processMessage callback is not configured");
			}
			const byte* data = message.payload.empty() ? nullptr : message.payload.data();
			ok = processMessage(data, message.payload.size(), writeResponse, &response);
		}
		catch (const std::exception& ex) {
			logWarn(std::string("NATS consumer: processing failed: ") + ex.what());
			return;
		}
		if (!ok) {
			logWarn("NATS consumer: processMessage callback returned failure");
			return;
		}

		const byte* responseData = response.empty() ? nullptr : response.data();
		connection.Publish(message.replyTo, "", responseData, response.size());
		logDebug(
			"NATS consumer: processed message (" + std::to_string(message.payload.size())
			+ "B), response size: " + std::to_string(response.size()) + "B");
	}
}

struct NatsServer::State {
	NatsClientConfig config{};
	IServer::ProcessMessageFn processMessage{ nullptr };
	NatsConnection connection{};
};

NatsServer::~NatsServer() {
	stop();
}

void NatsServer::configure(const char* jsonConfig, ProcessMessageFn processMessage) {
	if (processMessage == nullptr) {
		throw std::runtime_error("NATS consumer: processMessage callback is required");
	}
	if (jsonConfig == nullptr || jsonConfig[0] == '\0') {
		throw std::runtime_error("NATS consumer: empty configuration JSON");
	}

	NatsClientConfig config = LoadClientConfig("", 0, jsonConfig);
	if (config.name.empty()) {
		config.name = "NatsPlugin";
	}
	if (!IsPluginName(config.name)) {
		throw std::runtime_error("NATS consumer: \"name\" must be NatsPlugin or libNatsPlugin");
	}

	auto state = std::make_shared<State>();
	state->config = std::move(config);
	state->processMessage = processMessage;
	std::lock_guard<std::mutex> lock(stateMutex_);
	state_ = std::move(state);
}

void NatsServer::start() {
	stopRequested_.store(false, std::memory_order_release);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (!state) {
		logWarn("NATS consumer: configure was not called");
		return;
	}

	const NatsClientConfig& config = state->config;
	logInfo(
		"NATS consumer '" + config.name + "' is enabled. Subject: " + config.subject
		+ " | Broker: " + config.host + ":" + std::to_string(config.port));

	while (!stopRequested_.load(std::memory_order_acquire)) {
		try {
			state->connection.Open(config.host, config.port);
			state->connection.Subscribe(config.subject, kQueueGroup);
			logInfo("NATS consumer subscribed to " + config.subject + " queue group " + kQueueGroup);

			while (!stopRequested_.load(std::memory_order_acquire)) {
				const std::optional<NatsFrame> frame = state->connection.Read(1000);
				if (!frame.has_value()) {
					continue;
				}
				if (frame->kind == NatsFrameKind::Ping) {
					state->connection.SendPong();
				}
				else if (frame->kind == NatsFrameKind::Msg && !frame->noResponders) {
					HandleMessage(state->connection, *frame, state->processMessage);
				}
				else if (frame->kind == NatsFrameKind::Err) {
					throw std::runtime_error("NATS: " + frame->text);
				}
			}
		}
		catch (const std::exception& ex) {
			state->connection.Close();
			if (!stopRequested_.load(std::memory_order_acquire)) {
				logWarn(std::string("NATS consumer error: ") + ex.what() + ", retrying in 2 seconds");
				for (int i = 0; i < 20 && !stopRequested_.load(std::memory_order_acquire); ++i) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
			}
		}
	}

	state->connection.Close();
	logInfo("NATS consumer stopped");
}

void NatsServer::stop() {
	logInfo("Shutting down NATS consumer...");
	stopRequested_.store(true, std::memory_order_release);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (state) {
		state->connection.Close();
	}
}

#if defined(_WIN32)
#define NATS_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define NATS_PLUGIN_EXPORT extern "C"
#endif

NATS_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer() {
	return new NatsServer();
}

NATS_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server) {
	delete server;
}
