#include "NsqServer.h"

#include "NsqClient.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Nsq;

namespace {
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

	std::string normalizeRelaxedJson(std::string jsonSource) {
		bool inString = false;
		char prev = '\0';
		for (char& c : jsonSource) {
			if (c == '"' && prev != '\\') {
				inString = !inString;
			}
			if (!inString && c == '=') {
				c = ':';
			}
			prev = c;
		}
		return jsonSource;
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

	// Returns false when the message should be requeued by closing the connection.
	// Malformed messages are FIN'd so they are not delivered again.
	bool HandleMessage(
		NsqConnection& connection,
		const NsqClientConfig& config,
		IServer::ProcessMessageFn processMessage,
		const NsqMessage& message) {
		MessageEnvelope request;
		try {
			request = DecodeMessageBody(message.body.data(), message.body.size());
		}
		catch (const std::exception& ex) {
			logWarn(std::string("NSQ consumer: dropping malformed message: ") + ex.what());
			connection.Finish(message.id);
			connection.Ready(1);
			return true;
		}

		std::vector<byte> response;
		bool ok = false;
		try {
			if (processMessage == nullptr) {
				throw std::runtime_error("processMessage callback is not configured");
			}
			const byte* data = request.payload.empty() ? nullptr : request.payload.data();
			ok = processMessage(data, request.payload.size(), writeResponse, &response);
		}
		catch (const std::exception& ex) {
			logWarn(std::string("NSQ consumer: processing failed: ") + ex.what());
			return false;
		}
		if (!ok) {
			logWarn("NSQ consumer: processMessage callback returned failure");
			return false;
		}

		MessageEnvelope reply;
		reply.correlationId = request.correlationId;
		reply.replyTopic = request.replyTopic;
		reply.payload = std::move(response);
		const std::vector<byte> body = EncodeMessageBody(reply);
		connection.Publish(request.replyTopic, body);
		connection.Finish(message.id);
		connection.Ready(1);
		logDebug(
			"NSQ consumer: processed message " + request.correlationId
			+ " (" + std::to_string(request.payload.size()) + "B), response "
			+ std::to_string(reply.payload.size()) + "B");
		(void)config;
		return true;
	}
}

struct NsqServer::State {
	NsqClientConfig config{};
	IServer::ProcessMessageFn processMessage{ nullptr };
	NsqConnection connection{};
};

NsqServer::~NsqServer() {
	stop();
}

bool NsqServer::IsReady() const {
	return ready_.load(std::memory_order_acquire);
}

void NsqServer::configure(const char* jsonConfig, ProcessMessageFn processMessage) {
	if (processMessage == nullptr) {
		throw std::runtime_error("NSQ consumer: processMessage callback is required");
	}
	const std::string source = jsonConfig != nullptr ? jsonConfig : "";
	if (source.empty()) {
		throw std::runtime_error("NSQ consumer: empty configuration JSON");
	}

	NsqClientConfig config;
	try {
		ApplyConfigSource(normalizeRelaxedJson(source), config);
	}
	catch (const nlohmann::json::exception& ex) {
		throw std::runtime_error(std::string("NSQ consumer: invalid configuration JSON: ") + ex.what());
	}
	if (!IsPluginName(config.name)) {
		throw std::runtime_error("NSQ consumer: \"name\" must be NsqPlugin or libNsqPlugin");
	}
	if (config.host.empty()) {
		config.host = "localhost";
	}
	if (config.port == 0) {
		config.port = kDefaultPort;
	}
	if (config.requestTopic.empty()) {
		config.requestTopic = kDefaultRequestTopic;
	}
	if (config.rpcTimeoutMs == 0) {
		config.rpcTimeoutMs = kDefaultRpcTimeoutMs;
	}
	ValidateNsqName(config.requestTopic, "topic");

	auto state = std::make_shared<State>();
	state->config = std::move(config);
	state->processMessage = processMessage;
	std::lock_guard<std::mutex> lock(stateMutex_);
	state_ = std::move(state);
	ready_.store(false, std::memory_order_release);
}

void NsqServer::start() {
	stopRequested_.store(false, std::memory_order_release);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (!state) {
		logWarn("NSQ consumer: configure was not called");
		return;
	}

	const NsqClientConfig& config = state->config;
	logInfo(
		"NSQ consumer '" + config.name + "' is enabled. Topic: " + config.requestTopic
		+ " channel: " + kGatewayChannel
		+ " | nsqd: " + config.host + ":" + std::to_string(config.port));

	while (!stopRequested_.load(std::memory_order_acquire)) {
		ready_.store(false, std::memory_order_release);
		try {
			state->connection.Connect(config.host, config.port, config.rpcTimeoutMs);
			state->connection.Subscribe(config.requestTopic, kGatewayChannel);
			state->connection.Ready(1);
			ready_.store(true, std::memory_order_release);
			logInfo("NSQ consumer subscribed to " + config.requestTopic + " / " + kGatewayChannel);

			while (!stopRequested_.load(std::memory_order_acquire)) {
				const std::optional<NsqMessage> message = state->connection.WaitMessage(std::chrono::seconds(1));
				if (!message.has_value()) {
					continue;
				}
				if (!HandleMessage(state->connection, config, state->processMessage, *message)) {
					throw std::runtime_error("NSQ consumer: processing failed; reconnecting so nsqd can requeue");
				}
			}
		}
		catch (const std::exception& ex) {
			ready_.store(false, std::memory_order_release);
			state->connection.Close();
			if (!stopRequested_.load(std::memory_order_acquire)) {
				logWarn(std::string("NSQ consumer error: ") + ex.what() + ", retrying in 2 seconds");
				for (int i = 0; i < 20 && !stopRequested_.load(std::memory_order_acquire); ++i) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
			}
		}
	}

	ready_.store(false, std::memory_order_release);
	state->connection.Close();
	logInfo("NSQ consumer stopped");
}

void NsqServer::stop() {
	logInfo("Shutting down NSQ consumer...");
	stopRequested_.store(true, std::memory_order_release);
	ready_.store(false, std::memory_order_release);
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
#define NSQ_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define NSQ_PLUGIN_EXPORT extern "C"
#endif

NSQ_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer() {
	return new NsqServer();
}

NSQ_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server) {
	delete server;
}
