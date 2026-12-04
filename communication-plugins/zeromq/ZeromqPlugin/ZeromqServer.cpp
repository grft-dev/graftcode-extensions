#include "ZeromqServer.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include <zmq.hpp>

#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace Graftcode::Plugins::Zeromq
{
	namespace
	{
		constexpr std::chrono::milliseconds kPollSlice{ 50 };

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

		std::vector<unsigned char> CopyFrame(const zmq::message_t& incoming)
		{
			std::vector<unsigned char> frame(incoming.size());
			if (!frame.empty()) {
				std::memcpy(frame.data(), incoming.data(), frame.size());
			}
			return frame;
		}

		std::vector<std::vector<unsigned char>> RecvFrames(zmq::socket_t& socket)
		{
			std::vector<std::vector<unsigned char>> frames;
			while (true) {
				zmq::message_t incoming;
				const auto received = socket.recv(incoming, zmq::recv_flags::none);
				if (!received.has_value()) {
					throw std::runtime_error("ZeroMQ recv failed");
				}
				const bool more = incoming.more();
				frames.push_back(CopyFrame(incoming));
				if (!more) {
					break;
				}
			}
			return frames;
		}

		void SendFrame(zmq::socket_t& socket, const std::vector<unsigned char>& frame, zmq::send_flags flags)
		{
			zmq::message_t outgoing(frame.size());
			if (!frame.empty()) {
				std::memcpy(outgoing.data(), frame.data(), frame.size());
			}
			if (!socket.send(outgoing, flags)) {
				throw std::runtime_error("ZeroMQ send failed");
			}
		}

		bool PollIn(zmq::socket_t& socket, std::chrono::milliseconds timeout)
		{
			zmq_pollitem_t item{};
			item.socket = socket.handle();
			item.events = ZMQ_POLLIN;
			try {
				zmq::poll(&item, 1, timeout);
			}
			catch (const zmq::error_t& error) {
				if (error.num() == EINTR) {
					return false;
				}
				throw;
			}
			return (item.revents & ZMQ_POLLIN) != 0;
		}

		std::vector<unsigned char> JoinTail(const std::vector<std::vector<unsigned char>>& frames, std::size_t first)
		{
			std::size_t total = 0;
			for (std::size_t i = first; i < frames.size(); ++i) {
				total += frames[i].size();
			}
			std::vector<unsigned char> payload;
			payload.reserve(total);
			for (std::size_t i = first; i < frames.size(); ++i) {
				payload.insert(payload.end(), frames[i].begin(), frames[i].end());
			}
			return payload;
		}
	}

	ZeromqServer::~ZeromqServer()
	{
		stop();
	}

	void ZeromqServer::configure(const char* jsonConfig, ProcessMessageFn processMessage)
	{
		if (processMessage == nullptr) {
			throw std::runtime_error("ZeroMQ server: processMessage callback is required");
		}
		ZeromqClientConfig config;
		ApplyConfigSource(jsonConfig != nullptr ? jsonConfig : "", config);
		if (!IsPluginName(config.name)) {
			throw std::runtime_error("ZeroMQ server: name must be ZeromqPlugin or libZeromqPlugin");
		}
		if (config.host.empty()) {
			config.host = "localhost";
		}
		if (config.port == 0) {
			config.port = 5555;
		}
		if (config.rpcTimeoutMs == 0) {
			config.rpcTimeoutMs = 30000;
		}
		std::lock_guard<std::mutex> lock(stateMutex_);
		config_ = std::move(config);
		processMessage_ = processMessage;
		configured_ = true;
	}

	void ZeromqServer::start()
	{
		ZeromqClientConfig config;
		ProcessMessageFn processMessage = nullptr;
		{
			std::lock_guard<std::mutex> lock(stateMutex_);
			if (!configured_) {
				throw std::runtime_error("ZeroMQ server: configure before start");
			}
			config = config_;
			processMessage = processMessage_;
		}
		stopRequested_.store(false, std::memory_order_release);
		// The gateway binds every interface. host is the address clients connect to.
		const std::string endpoint = "tcp://*:" + std::to_string(config.port);
		LogInfo("ZeroMQ server '" + config.name + "' binds " + endpoint);

		while (!stopRequested_.load(std::memory_order_acquire)) {
			try {
				zmq::context_t context{ 1 };
				zmq::socket_t router(context, zmq::socket_type::router);
				router.set(zmq::sockopt::linger, 0);
				router.set(zmq::sockopt::sndtimeo, 1000);
				router.set(zmq::sockopt::router_mandatory, 1);
				router.bind(endpoint);
				LogInfo("ZeroMQ server is listening on " + endpoint);

				while (!stopRequested_.load(std::memory_order_acquire)) {
					if (!PollIn(router, kPollSlice)) {
						continue;
					}
					// ROUTER receives [identity][correlation-id][payload] from a DEALER.
					const std::vector<std::vector<unsigned char>> frames = RecvFrames(router);
					if (frames.size() < 3 || frames[1].empty()) {
						LogWarn("ZeroMQ server: dropped a request without identity and correlation id");
						continue;
					}
					const std::vector<unsigned char>& identity = frames[0];
					const std::vector<unsigned char>& correlation = frames[1];
					const std::vector<unsigned char> request = JoinTail(frames, 2);

					std::vector<unsigned char> response;
					auto writeResponse = [](void* writeContext, const unsigned char* data, std::size_t size) {
						auto* out = static_cast<std::vector<unsigned char>*>(writeContext);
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
					bool accepted = false;
					try {
						accepted = processMessage != nullptr
							&& processMessage(requestData, request.size(), writeResponse, &response);
					}
					catch (const std::exception& ex) {
						LogWarn(std::string("ZeroMQ server: processMessage failed: ") + ex.what());
						continue;
					}
					if (!accepted) {
						LogWarn("ZeroMQ server: processMessage callback returned failure");
						continue;
					}
					SendFrame(router, identity, zmq::send_flags::sndmore);
					SendFrame(router, correlation, zmq::send_flags::sndmore);
					SendFrame(router, response, zmq::send_flags::none);
				}
			}
			catch (const std::exception& ex) {
				if (!stopRequested_.load(std::memory_order_acquire)) {
					LogWarn(std::string("ZeroMQ server error: ") + ex.what());
					std::this_thread::sleep_for(std::chrono::milliseconds(200));
				}
			}
		}
		LogInfo("ZeroMQ server stopped");
	}

	void ZeromqServer::stop()
	{
		stopRequested_.store(true, std::memory_order_release);
	}
}

#if defined(_WIN32)
#define ZEROMQ_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define ZEROMQ_PLUGIN_EXPORT extern "C"
#endif

ZEROMQ_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer()
{
	return new Graftcode::Plugins::Zeromq::ZeromqServer();
}

ZEROMQ_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server)
{
	delete server;
}
