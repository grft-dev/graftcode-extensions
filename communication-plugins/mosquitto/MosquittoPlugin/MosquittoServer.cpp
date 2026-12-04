#include "MosquittoServer.h"

#include "MosquittoClient.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Mosquitto;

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

	bool WaitForPubAck(
		MosquittoConnection& connection,
		std::uint16_t packetId,
		std::chrono::milliseconds timeout,
		std::deque<MqttIncoming>& deferred,
		const std::atomic_bool& stopRequested) {
		const auto deadline = std::chrono::steady_clock::now() + timeout;
		while (!stopRequested.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
			const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
				deadline - std::chrono::steady_clock::now());
			const auto slice = remaining.count() > 1000 ? std::chrono::milliseconds(1000) : remaining;
			const auto packet = connection.ReadPacket(slice.count() > 0 ? slice : std::chrono::milliseconds(0));
			if (!packet.has_value()) {
				continue;
			}
			if (packet->type == MqttPacketType::PubAck && packet->packetId == packetId) {
				return packet->reasonCode < 0x80;
			}
			if (packet->type == MqttPacketType::Publish) {
				deferred.push_back(*packet);
			}
			else if (packet->type == MqttPacketType::PingReq) {
				connection.SendPingResp();
			}
			else if (packet->type == MqttPacketType::Disconnect) {
				throw std::runtime_error("Mosquitto: broker disconnected");
			}
		}
		return false;
	}

	void HandlePublish(
		MosquittoConnection& connection,
		const MosquittoClientConfig& config,
		IServer::ProcessMessageFn processMessage,
		const MqttIncoming& request,
		std::deque<MqttIncoming>& deferred,
		const std::atomic_bool& stopRequested) {
		if (request.qos == 2) {
			throw std::runtime_error("Mosquitto: QoS 2 publish is not supported");
		}
		const bool needAck = request.qos > 0;
		const auto ack = [&] {
			if (!needAck) {
				return;
			}
			try {
				connection.SendPubAck(request.packetId);
			}
			catch (const std::exception& ex) {
				logWarn(std::string("Mosquitto consumer: PUBACK failed: ") + ex.what());
			}
		};

		if (!request.properties.hasResponseTopic || request.properties.responseTopic.empty()
			|| !request.properties.hasCorrelationData || request.properties.correlationData.empty()) {
			logWarn("Mosquitto consumer: dropping publish without response-topic and correlation-data");
			ack();
			return;
		}

		std::vector<byte> response;
		try {
			if (processMessage == nullptr) {
				throw std::runtime_error("processMessage callback is not configured");
			}
			const byte* data = request.payload.empty() ? nullptr : request.payload.data();
			const bool ok = processMessage(data, request.payload.size(), writeResponse, &response);
			if (!ok) {
				logWarn("Mosquitto consumer: processMessage callback returned failure");
			}
		}
		catch (const std::exception& ex) {
			logWarn(std::string("Mosquitto consumer: processMessage failed: ") + ex.what());
			ack();
			return;
		}

		try {
			MqttMessage reply;
			reply.topic = request.properties.responseTopic;
			reply.payload = std::move(response);
			reply.includeCorrelation = true;
			reply.correlationData = request.properties.correlationData;
			const std::uint16_t responseId = connection.SendPublish(reply, false);
			if (!WaitForPubAck(
				connection,
				responseId,
				std::chrono::milliseconds(config.rpcTimeoutMs),
				deferred,
				stopRequested)) {
				logWarn("Mosquitto consumer: response publish was not acknowledged");
			}
			logDebug(
				"Mosquitto consumer: processed "
				+ std::to_string(request.payload.size()) + "B, response "
				+ std::to_string(reply.payload.size()) + "B");
		}
		catch (const std::exception& ex) {
			logWarn(std::string("Mosquitto consumer: response publish failed: ") + ex.what());
		}
		ack();
	}
}

struct MosquittoServer::State {
	MosquittoClientConfig config{};
	IServer::ProcessMessageFn processMessage{ nullptr };
	MosquittoConnection connection{};
};

MosquittoServer::~MosquittoServer() {
	stop();
}

void MosquittoServer::configure(const char* jsonConfig, ProcessMessageFn processMessage) {
	if (processMessage == nullptr) {
		throw std::runtime_error("Mosquitto consumer: processMessage callback is required");
	}
	const std::string source = jsonConfig != nullptr ? jsonConfig : "";
	if (source.empty()) {
		throw std::runtime_error("Mosquitto consumer: empty configuration JSON");
	}

	MosquittoClientConfig config;
	try {
		ApplyConfigSource(normalizeRelaxedJson(source), config);
	}
	catch (const nlohmann::json::exception& ex) {
		throw std::runtime_error(std::string("Mosquitto consumer: invalid configuration JSON: ") + ex.what());
	}
	if (!IsPluginName(config.name)) {
		throw std::runtime_error("Mosquitto consumer: \"name\" must be MosquittoPlugin or libMosquittoPlugin");
	}
	if (config.host.empty()) {
		config.host = "localhost";
	}
	if (config.port == 0) {
		config.port = 1883;
	}
	if (config.requestTopic.empty()) {
		config.requestTopic = "graft/requests";
	}
	if (config.replyTopic.empty()) {
		config.replyTopic = "graft/replies";
	}
	if (config.rpcTimeoutMs == 0) {
		config.rpcTimeoutMs = 30000;
	}
	ValidateTopic(config.requestTopic);
	ValidateTopic(config.replyTopic);

	auto state = std::make_shared<State>();
	state->config = std::move(config);
	state->processMessage = processMessage;
	std::lock_guard<std::mutex> lock(stateMutex_);
	state_ = std::move(state);
}

void MosquittoServer::start() {
	stopRequested_.store(false, std::memory_order_release);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (!state) {
		logWarn("Mosquitto consumer: configure was not called");
		return;
	}

	const MosquittoClientConfig& config = state->config;
	logInfo(
		"Mosquitto consumer '" + config.name + "' is enabled. Request topic: " + config.requestTopic
		+ " | Broker: " + config.host + ":" + std::to_string(config.port));

	while (!stopRequested_.load(std::memory_order_acquire)) {
		try {
			state->connection.ConnectBroker(config, MakeClientId("grafts"));
			state->connection.Subscribe(config.requestTopic);
			logInfo("Mosquitto consumer subscribed to " + config.requestTopic);

			std::deque<MqttIncoming> deferred;
			while (!stopRequested_.load(std::memory_order_acquire)) {
				MqttIncoming packet;
				if (!deferred.empty()) {
					packet = std::move(deferred.front());
					deferred.pop_front();
				}
				else {
					const auto next = state->connection.ReadPacket(std::chrono::milliseconds(1000));
					if (!next.has_value()) {
						continue;
					}
					packet = *next;
				}
				if (packet.type == MqttPacketType::Publish) {
					HandlePublish(
						state->connection,
						config,
						state->processMessage,
						packet,
						deferred,
						stopRequested_);
				}
				else if (packet.type == MqttPacketType::PingReq) {
					state->connection.SendPingResp();
				}
				else if (packet.type == MqttPacketType::Disconnect) {
					throw std::runtime_error("Mosquitto: broker disconnected");
				}
			}
		}
		catch (const std::exception& ex) {
			state->connection.Close();
			if (!stopRequested_.load(std::memory_order_acquire)) {
				logWarn(std::string("Mosquitto consumer error: ") + ex.what() + ", retrying in 2 seconds");
				for (int i = 0; i < 20 && !stopRequested_.load(std::memory_order_acquire); ++i) {
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
			}
		}
	}

	state->connection.Close();
	logInfo("Mosquitto consumer stopped");
}

void MosquittoServer::stop() {
	logInfo("Shutting down Mosquitto consumer...");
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
#define MOSQUITTO_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define MOSQUITTO_PLUGIN_EXPORT extern "C"
#endif

MOSQUITTO_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer() {
	return new MosquittoServer();
}

MOSQUITTO_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server) {
	delete server;
}
