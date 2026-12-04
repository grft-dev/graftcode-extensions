#include "BullServer.h"

#include "BullClient.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Bull;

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

	void HandlePop(
		BullConnection& connection,
		IServer::ProcessMessageFn processMessage,
		const BullPop& pop) {
		BullEnvelope request;
		try {
			request = DecodeEnvelope(pop.value.data(), pop.value.size());
		}
		catch (const std::exception& ex) {
			logWarn(std::string("Bull consumer: dropping malformed message: ") + ex.what());
			return;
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
			logWarn(std::string("Bull consumer: processing failed: ") + ex.what());
			return;
		}
		if (!ok) {
			logWarn("Bull consumer: processMessage callback returned failure");
			return;
		}

		BullEnvelope reply;
		reply.correlationId = request.correlationId;
		reply.replyList = request.replyList;
		reply.payload = std::move(response);
		const std::vector<byte> body = EncodeEnvelope(reply);
		connection.RPush(request.replyList, body);
		logDebug(
			"Bull consumer: processed message (" + std::to_string(request.payload.size())
			+ "B), response " + std::to_string(reply.payload.size()) + "B");
	}
}

struct BullServer::State {
	BullClientConfig config{};
	IServer::ProcessMessageFn processMessage{ nullptr };
	BullConnection connection{};
};

BullServer::~BullServer() {
	stop();
}

void BullServer::configure(const char* jsonConfig, ProcessMessageFn processMessage) {
	if (processMessage == nullptr) {
		throw std::runtime_error("Bull consumer: processMessage callback is required");
	}
	const std::string source = jsonConfig != nullptr ? jsonConfig : "";
	if (source.empty()) {
		throw std::runtime_error("Bull consumer: empty configuration JSON");
	}

	BullClientConfig config;
	try {
		ApplyConfigSource(normalizeRelaxedJson(source), config);
	}
	catch (const nlohmann::json::exception& ex) {
		throw std::runtime_error(std::string("Bull consumer: invalid configuration JSON: ") + ex.what());
	}
	if (!IsPluginName(config.name)) {
		throw std::runtime_error("Bull consumer: \"name\" must be BullPlugin or libBullPlugin");
	}
	if (config.host.empty()) {
		config.host = "localhost";
	}
	if (config.port == 0) {
		config.port = 6379;
	}
	if (config.requestQueue.empty()) {
		config.requestQueue = "graft.requests";
	}
	if (config.rpcTimeoutMs == 0) {
		config.rpcTimeoutMs = 30000;
	}

	auto state = std::make_shared<State>();
	state->config = std::move(config);
	state->processMessage = processMessage;
	std::lock_guard<std::mutex> lock(stateMutex_);
	state_ = std::move(state);
}

void BullServer::start() {
	stopRequested_.store(false, std::memory_order_release);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (!state) {
		logWarn("Bull consumer: configure was not called");
		return;
	}

	const BullClientConfig& config = state->config;
	const std::string requestList = WaitListName(config.requestQueue);
	logInfo(
		"Bull consumer '" + config.name + "' is enabled. List: " + requestList
		+ " | Redis: " + config.host + ":" + std::to_string(config.port));

	while (!stopRequested_.load(std::memory_order_acquire)) {
		try {
			state->connection.Connect(config.host, config.port);
			logInfo("Bull consumer popping list " + requestList);

			while (!stopRequested_.load(std::memory_order_acquire)) {
				const std::optional<BullPop> pop = state->connection.BlPop(
					requestList,
					BlpopSecondsFromTimeout(config.rpcTimeoutMs));
				if (!pop.has_value()) {
					continue;
				}
				HandlePop(state->connection, state->processMessage, *pop);
			}
		}
		catch (const std::exception& ex) {
			state->connection.Close();
			if (!stopRequested_.load(std::memory_order_acquire)) {
				logWarn(std::string("Bull consumer error: ") + ex.what() + ", retrying in 2 seconds");
				for (int i = 0; i < 20 && !stopRequested_.load(std::memory_order_acquire); ++i) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
			}
		}
	}

	state->connection.Close();
	logInfo("Bull consumer stopped");
}

void BullServer::stop() {
	logInfo("Shutting down Bull consumer...");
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
#define BULL_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define BULL_PLUGIN_EXPORT extern "C"
#endif

BULL_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer() {
	return new BullServer();
}

BULL_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server) {
	delete server;
}
