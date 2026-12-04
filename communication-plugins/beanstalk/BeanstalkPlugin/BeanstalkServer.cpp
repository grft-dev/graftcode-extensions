#include "BeanstalkServer.h"

#include "BeanstalkClient.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Beanstalk;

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

	void HandleJob(
		BeanstalkConnection& connection,
		const BeanstalkClientConfig& config,
		IServer::ProcessMessageFn processMessage,
		const BeanstalkJob& job) {
		JobEnvelope request;
		try {
			request = DecodeJobBody(job.body.data(), job.body.size());
		}
		catch (const std::exception& ex) {
			logWarn(std::string("Beanstalk consumer: dropping malformed job: ") + ex.what());
			connection.Delete(job.id);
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
			logWarn(std::string("Beanstalk consumer: processing failed: ") + ex.what());
			connection.Release(job.id, 0, 0);
			return;
		}
		if (!ok) {
			logWarn("Beanstalk consumer: processMessage callback returned failure");
			connection.Release(job.id, 0, 0);
			return;
		}

		JobEnvelope reply;
		reply.correlationId = request.correlationId;
		reply.replyTube = request.replyTube;
		reply.payload = std::move(response);
		const std::vector<byte> body = EncodeJobBody(reply);
		connection.PutOnTube(request.replyTube, 0, 0, TtrSecondsFromTimeout(config.rpcTimeoutMs), body);
		connection.Delete(job.id);
		logDebug(
			"Beanstalk consumer: processed job " + std::to_string(job.id)
			+ " (" + std::to_string(request.payload.size()) + "B), response "
			+ std::to_string(reply.payload.size()) + "B");
	}
}

struct BeanstalkServer::State {
	BeanstalkClientConfig config{};
	IServer::ProcessMessageFn processMessage{ nullptr };
	BeanstalkConnection connection{};
};

BeanstalkServer::~BeanstalkServer() {
	stop();
}

void BeanstalkServer::configure(const char* jsonConfig, ProcessMessageFn processMessage) {
	if (processMessage == nullptr) {
		throw std::runtime_error("Beanstalk consumer: processMessage callback is required");
	}
	const std::string source = jsonConfig != nullptr ? jsonConfig : "";
	if (source.empty()) {
		throw std::runtime_error("Beanstalk consumer: empty configuration JSON");
	}

	BeanstalkClientConfig config;
	try {
		ApplyConfigSource(normalizeRelaxedJson(source), config);
	}
	catch (const nlohmann::json::exception& ex) {
		throw std::runtime_error(std::string("Beanstalk consumer: invalid configuration JSON: ") + ex.what());
	}
	if (!IsPluginName(config.name)) {
		throw std::runtime_error("Beanstalk consumer: \"name\" must be BeanstalkPlugin or libBeanstalkPlugin");
	}
	if (config.host.empty()) {
		config.host = "localhost";
	}
	if (config.port == 0) {
		config.port = 11300;
	}
	if (config.tube.empty()) {
		config.tube = "graft.requests";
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

void BeanstalkServer::start() {
	stopRequested_.store(false, std::memory_order_release);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (!state) {
		logWarn("Beanstalk consumer: configure was not called");
		return;
	}

	const BeanstalkClientConfig& config = state->config;
	logInfo(
		"Beanstalk consumer '" + config.name + "' is enabled. Tube: " + config.tube
		+ " | Broker: " + config.host + ":" + std::to_string(config.port));

	while (!stopRequested_.load(std::memory_order_acquire)) {
		try {
			state->connection.Connect(config.host, config.port);
			state->connection.Watch(config.tube);
			if (config.tube != "default") {
				state->connection.Ignore("default");
			}
			logInfo("Beanstalk consumer watching tube " + config.tube);

			while (!stopRequested_.load(std::memory_order_acquire)) {
				const std::optional<BeanstalkJob> job = state->connection.ReserveWithTimeout(1);
				if (!job.has_value()) {
					continue;
				}
				HandleJob(state->connection, config, state->processMessage, *job);
			}
		}
		catch (const std::exception& ex) {
			state->connection.Close();
			if (!stopRequested_.load(std::memory_order_acquire)) {
				logWarn(std::string("Beanstalk consumer error: ") + ex.what() + ", retrying in 2 seconds");
				for (int i = 0; i < 20 && !stopRequested_.load(std::memory_order_acquire); ++i) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
			}
		}
	}

	state->connection.Close();
	logInfo("Beanstalk consumer stopped");
}

void BeanstalkServer::stop() {
	logInfo("Shutting down Beanstalk consumer...");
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
#define BEANSTALK_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define BEANSTALK_PLUGIN_EXPORT extern "C"
#endif

BEANSTALK_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer() {
	return new BeanstalkServer();
}

BEANSTALK_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server) {
	delete server;
}
