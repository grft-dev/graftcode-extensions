#include "CrossbarServer.h"

#include "CrossbarClient.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Crossbar;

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

	bool LooksLikeJson(const std::string& text) {
		const auto start = text.find_first_not_of(" \t\r\n");
		return start != std::string::npos && (text[start] == '{' || text[start] == '[');
	}

	std::string normalizeRelaxedJson(std::string jsonSource) {
		bool inString = false;
		char prev = '\0';
		for (char& character : jsonSource) {
			if (character == '"' && prev != '\\') {
				inString = !inString;
			}
			if (!inString && character == '=') {
				character = ':';
			}
			prev = character;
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

	void HandleInvocation(
		WampConnection& connection,
		const nlohmann::json& message,
		IServer::ProcessMessageFn processMessage) {
		const std::uint64_t requestId = WampIdAt(message, 1);
		try {
			const std::vector<byte> request = PayloadFromKwargs(message, 5);
			if (processMessage == nullptr) {
				throw std::runtime_error("processMessage callback is not configured");
			}
			std::vector<byte> response;
			const byte* data = request.empty() ? nullptr : request.data();
			if (!processMessage(data, request.size(), writeResponse, &response)) {
				throw std::runtime_error("processMessage callback returned failure");
			}
			SendYield(connection, requestId, response);
			logDebug(
				"Crossbar consumer: processed invocation " + std::to_string(requestId)
				+ " (" + std::to_string(request.size()) + "B), response "
				+ std::to_string(response.size()) + "B");
		}
		catch (const std::exception& ex) {
			logWarn(std::string("Crossbar consumer: invocation failed: ") + ex.what());
			SendInvocationError(connection, requestId, ex.what());
		}
	}
}

struct CrossbarServer::State {
	CrossbarClientConfig config{};
	IServer::ProcessMessageFn processMessage{ nullptr };
	WampConnection connection{};
};

CrossbarServer::~CrossbarServer() {
	stop();
}

void CrossbarServer::configure(const char* jsonConfig, ProcessMessageFn processMessage) {
	if (processMessage == nullptr) {
		throw std::runtime_error("Crossbar consumer: processMessage callback is required");
	}
	std::string source = jsonConfig != nullptr ? jsonConfig : "";
	if (source.find_first_not_of(" \t\r\n") == std::string::npos) {
		throw std::runtime_error("Crossbar consumer: empty configuration JSON");
	}
	if (LooksLikeJson(source)) {
		source = normalizeRelaxedJson(source);
	}

	CrossbarClientConfig config;
	try {
		ApplyConfigSource(source, config);
	}
	catch (const nlohmann::json::exception& ex) {
		throw std::runtime_error(std::string("Crossbar consumer: invalid configuration JSON: ") + ex.what());
	}
	if (!IsPluginName(config.name)) {
		throw std::runtime_error("Crossbar consumer: \"name\" must be CrossbarPlugin or libCrossbarPlugin");
	}
	if (config.host.empty()) {
		config.host = "localhost";
	}
	if (config.port == 0) {
		config.port = 8080;
	}
	if (config.realm.empty()) {
		config.realm = "realm1";
	}
	if (config.procedure.empty()) {
		config.procedure = "graft.invoke";
	}
	config.path = NormalizePath(config.path);
	if (config.rpcTimeoutMs == 0) {
		config.rpcTimeoutMs = 30000;
	}

	auto state = std::make_shared<State>();
	state->config = std::move(config);
	state->processMessage = processMessage;
	std::lock_guard<std::mutex> lock(stateMutex_);
	if (state_) {
		state_->connection.Close();
	}
	state_ = std::move(state);
}

void CrossbarServer::start() {
	stopRequested_.store(false, std::memory_order_release);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (!state) {
		logWarn("Crossbar consumer: configure was not called");
		return;
	}

	const CrossbarClientConfig& config = state->config;
	logInfo(
		"Crossbar consumer '" + config.name + "' is enabled. Procedure: " + config.procedure
		+ " | Router: " + config.host + ":" + std::to_string(config.port) + config.path
		+ " | Realm: " + config.realm);

	while (!stopRequested_.load(std::memory_order_acquire)) {
		try {
			state->connection.Connect(config.host, config.port, config.path);
			SendHello(state->connection, config.realm, "callee");
			ExpectWelcome(state->connection, 10000);
			const std::uint64_t registerId = 1;
			SendRegister(state->connection, registerId, config.procedure);
			const std::uint64_t registrationId = ExpectRegistered(state->connection, registerId, 10000);
			logInfo(
				"Crossbar consumer registered " + config.procedure
				+ " as registration " + std::to_string(registrationId));

			while (!stopRequested_.load(std::memory_order_acquire)) {
				const std::optional<std::string> text = state->connection.ReadText(1000);
				if (!text.has_value()) {
					continue;
				}
				const WampMessage message = ParseWampMessage(*text);
				if (message.type == 68) {
					HandleInvocation(state->connection, message.message, state->processMessage);
				}
				else if (message.type == 3 || message.type == 6) {
					throw std::runtime_error("Crossbar: WAMP session closed");
				}
				else if (message.type == 8) {
					logWarn(DescribeWampError(message.message));
				}
			}
		}
		catch (const std::exception& ex) {
			state->connection.Close();
			if (!stopRequested_.load(std::memory_order_acquire)) {
				logWarn(std::string("Crossbar consumer error: ") + ex.what() + ", retrying in 2 seconds");
				for (int i = 0; i < 20 && !stopRequested_.load(std::memory_order_acquire); ++i) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
			}
		}
	}

	state->connection.Close();
	logInfo("Crossbar consumer stopped");
}

void CrossbarServer::stop() {
	logInfo("Shutting down Crossbar consumer...");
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
#define CROSSBAR_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define CROSSBAR_PLUGIN_EXPORT extern "C"
#endif

CROSSBAR_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer() {
	return new CrossbarServer();
}

CROSSBAR_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server) {
	delete server;
}
