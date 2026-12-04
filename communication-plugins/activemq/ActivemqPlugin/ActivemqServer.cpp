#include "ActivemqServer.h"

#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>

using namespace Graftcode::Plugins::Activemq;
using namespace GraftcodeGateway;

namespace
{
	std::string FrameErrorText(const StompFrame& frame)
	{
		const std::string message = frame.HeaderOrEmpty("message");
		std::string body(frame.body.begin(), frame.body.end());
		if (!message.empty() && !body.empty()) {
			return message + ": " + body;
		}
		if (!message.empty()) {
			return message;
		}
		if (!body.empty()) {
			return body;
		}
		return "broker sent ERROR";
	}
}

ActivemqServer::~ActivemqServer()
{
	stop();
}

void ActivemqServer::configure(const char* jsonConfig, ProcessMessageFn processMessage)
{
	if (processMessage == nullptr) {
		throw std::runtime_error("ActiveMQ: processMessage callback is required");
	}
	config_ = ActivemqClient::ParseServerConfig(jsonConfig != nullptr ? jsonConfig : "");
	process_ = processMessage;
	configured_ = true;
}

void ActivemqServer::HandleMessage(
	const std::shared_ptr<StompConnection>& connection,
	const StompFrame& message)
{
	const std::string replyTo = message.HeaderOrEmpty("reply-to");
	const std::string correlationId = message.HeaderOrEmpty("correlation-id");
	const ProcessMessageFn process = process_;
	if (process == nullptr) {
		throw std::runtime_error("ActiveMQ: processMessage callback is not configured");
	}

	std::vector<IServer::byte> response;
	auto writeResponse = [](void* context, const IServer::byte* data, std::size_t size) {
		auto* out = static_cast<std::vector<IServer::byte>*>(context);
		if (out == nullptr) {
			return;
		}
		if (data == nullptr || size == 0) {
			out->clear();
			return;
		}
		out->assign(data, data + size);
	};

	if (!process(message.body.data(), message.body.size(), writeResponse, &response)) {
		std::lock_guard<std::mutex> lock(logMutex_);
		std::cout << "[WARN] ActiveMQ consumer: processMessage returned failure" << std::endl;
		return;
	}
	if (replyTo.empty()) {
		std::lock_guard<std::mutex> lock(logMutex_);
		std::cout << "[WARN] ActiveMQ consumer: request has no reply-to, response was not published" << std::endl;
		return;
	}

	connection->SendBytes(
		replyTo,
		{ { "correlation-id", correlationId } },
		response.data(),
		response.size());
}

void ActivemqServer::start()
{
	if (!configured_) {
		throw std::runtime_error("ActiveMQ: configure must be called before start");
	}

	stop_.store(false, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(logMutex_);
		std::cout << "[INFO] ActiveMQ consumer '" << config_.name
			<< "' queue " << config_.queue
			<< " broker " << config_.host << ":" << config_.port << std::endl;
	}

	while (!stop_.load(std::memory_order_acquire)) {
		std::shared_ptr<StompConnection> connection;
		try {
			connection = std::make_shared<StompConnection>();
			{
				std::lock_guard<std::mutex> lock(stateMutex_);
				active_ = connection;
			}
			connection->Connect(config_);
			connection->Subscribe(StompDestination(config_.queue));
			{
				std::lock_guard<std::mutex> lock(stateMutex_);
				consuming_ = true;
			}
			consumingCv_.notify_all();
			{
				std::lock_guard<std::mutex> lock(logMutex_);
				std::cout << "[INFO] ActiveMQ consumer subscribed to "
					<< StompDestination(config_.queue) << std::endl;
			}

			while (!stop_.load(std::memory_order_acquire)) {
				StompFrame frame;
				if (!connection->ReadFrame(frame, std::chrono::milliseconds(200))) {
					continue;
				}
				if (frame.command == "MESSAGE") {
					try {
						HandleMessage(connection, frame);
					}
					catch (const std::exception& ex) {
						std::lock_guard<std::mutex> lock(logMutex_);
						std::cout << "[WARN] ActiveMQ consumer: " << ex.what() << std::endl;
					}
				}
				else if (frame.command == "ERROR") {
					throw std::runtime_error(FrameErrorText(frame));
				}
			}
		}
		catch (const std::exception& ex) {
			if (!stop_.load(std::memory_order_acquire)) {
				std::lock_guard<std::mutex> lock(logMutex_);
				std::cout << "[WARN] ActiveMQ consumer: " << ex.what() << ", retrying in 2 seconds" << std::endl;
			}
		}

		{
			std::lock_guard<std::mutex> lock(stateMutex_);
			consuming_ = false;
			if (active_ == connection) {
				active_.reset();
			}
		}
		consumingCv_.notify_all();
		if (connection) {
			connection->Close();
		}

		if (!stop_.load(std::memory_order_acquire)) {
			std::unique_lock<std::mutex> lock(stateMutex_);
			consumingCv_.wait_for(lock, std::chrono::seconds(2), [this] {
				return stop_.load(std::memory_order_acquire);
			});
		}
	}

	{
		std::lock_guard<std::mutex> lock(logMutex_);
		std::cout << "[INFO] ActiveMQ consumer stopped" << std::endl;
	}
}

void ActivemqServer::stop()
{
	std::shared_ptr<StompConnection> connection;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		stop_.store(true, std::memory_order_release);
		consuming_ = false;
		connection = active_;
	}
	consumingCv_.notify_all();
	if (connection) {
		connection->Close();
	}
}

bool ActivemqServer::WaitUntilConsuming(std::chrono::milliseconds timeout)
{
	std::unique_lock<std::mutex> lock(stateMutex_);
	consumingCv_.wait_for(lock, timeout, [this] {
		return consuming_ || stop_.load(std::memory_order_acquire);
	});
	return consuming_;
}

#if defined(_WIN32)
#define ACTIVEMQ_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define ACTIVEMQ_PLUGIN_EXPORT extern "C"
#endif

ACTIVEMQ_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer()
{
	return new ActivemqServer();
}

ACTIVEMQ_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server)
{
	delete server;
}
