#include "MalamuteServer.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace Graftcode::Plugins::Malamute
{
	namespace
	{
		std::mutex g_logMutex;

		void LogInfo(const std::string& message)
		{
			std::lock_guard<std::mutex> lock(g_logMutex);
			std::cout << "[INFO] " << message << std::endl;
		}

		void LogWarn(const std::string& message)
		{
			std::lock_guard<std::mutex> lock(g_logMutex);
			std::cout << "[WARN] " << message << std::endl;
		}

		std::string MakeGatewayAddress()
		{
			static std::atomic<std::uint64_t> sequence{ 0 };
			const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
			return "g" + std::to_string(stamp) + "-" + std::to_string(sequence.fetch_add(1));
		}
	}

	MalamuteServer::~MalamuteServer()
	{
		stop();
	}

	void MalamuteServer::configure(const char* jsonConfig, ProcessMessageFn processMessage)
	{
		if (processMessage == nullptr) {
			throw std::runtime_error("Malamute server: processMessage callback is required");
		}
		MalamuteClientConfig config;
		ApplyConfigSource(jsonConfig != nullptr ? jsonConfig : "", config);
		if (!IsPluginName(config.name)) {
			throw std::runtime_error("Malamute server: name must be MalamutePlugin or libMalamutePlugin");
		}
		if (config.host.empty()) {
			config.host = "localhost";
		}
		if (config.port == 0) {
			config.port = 9999;
		}
		if (config.service.empty()) {
			config.service = "graft";
		}
		if (config.rpcTimeoutMs == 0) {
			config.rpcTimeoutMs = 30000;
		}
		std::lock_guard<std::mutex> lock(stateMutex_);
		config_ = std::move(config);
		processMessage_ = processMessage;
		configured_ = true;
	}

	void MalamuteServer::OnDeliver(MalamuteSession& session, const MalamuteMessage& message)
	{
		ProcessMessageFn processMessage = nullptr;
		std::uint32_t timeoutMs = 30000;
		{
			std::lock_guard<std::mutex> lock(stateMutex_);
			processMessage = processMessage_;
			timeoutMs = config_.rpcTimeoutMs;
		}
		if (processMessage == nullptr) {
			LogWarn("Malamute server: processMessage callback is not configured");
			return;
		}

		const std::vector<unsigned char> request = JoinContent(message);
		std::vector<unsigned char> response;
		auto writeResponse = [](void* context, const unsigned char* data, std::size_t size) {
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
		const unsigned char* requestData = request.empty() ? nullptr : request.data();
		if (!processMessage(requestData, request.size(), writeResponse, &response)) {
			LogWarn("Malamute server: processMessage callback returned failure");
			return;
		}
		if (message.sender.empty()) {
			LogWarn("Malamute server: SERVICE-DELIVER has no sender");
			return;
		}
		session.SendService(
			message.sender,
			message.subject,
			message.tracker,
			timeoutMs,
			std::move(response));
	}

	void MalamuteServer::start()
	{
		MalamuteClientConfig config;
		{
			std::lock_guard<std::mutex> lock(stateMutex_);
			if (!configured_) {
				throw std::runtime_error("Malamute server: configure before start");
			}
			config = config_;
		}
		stopRequested_.store(false, std::memory_order_release);
		LogInfo(
			"Malamute server '" + config.name + "' offers service " + config.service
			+ " at " + config.host + ":" + std::to_string(config.port));

		while (!stopRequested_.load(std::memory_order_acquire)) {
			std::shared_ptr<MalamuteSession> session;
			try {
				session = std::make_shared<MalamuteSession>(
					config.host,
					config.port,
					MakeGatewayAddress(),
					config.rpcTimeoutMs);
				{
					std::lock_guard<std::mutex> lock(stateMutex_);
					if (stopRequested_.load(std::memory_order_acquire)) {
						break;
					}
					active_ = session;
				}
				session->Run(
					config.service,
					[this](MalamuteSession& active, const MalamuteMessage& message) {
						OnDeliver(active, message);
					});
			}
			catch (const std::exception& ex) {
				if (!stopRequested_.load(std::memory_order_acquire)) {
					LogWarn(std::string("Malamute server error: ") + ex.what());
				}
			}
			{
				std::lock_guard<std::mutex> lock(stateMutex_);
				if (active_ == session) {
					active_.reset();
				}
			}
			if (!stopRequested_.load(std::memory_order_acquire)) {
				std::this_thread::sleep_for(std::chrono::milliseconds(500));
			}
		}
		LogInfo("Malamute server stopped");
	}

	void MalamuteServer::stop()
	{
		stopRequested_.store(true, std::memory_order_release);
		std::shared_ptr<MalamuteSession> session;
		{
			std::lock_guard<std::mutex> lock(stateMutex_);
			session = active_;
		}
		if (session) {
			session->RequestStop();
		}
	}

#if defined(_WIN32)
#define MALAMUTE_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define MALAMUTE_PLUGIN_EXPORT extern "C"
#endif

	MALAMUTE_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer()
	{
		return new MalamuteServer();
	}

	MALAMUTE_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server)
	{
		delete server;
	}
}
