// Replace <Name> and <Stem> before saving this as
// communication-plugins/<id>/<Stem>/<Name>Server.cpp.
// This file is a template, not a build input.
// configure does not connect. start connects and consumes until stop.

#include "<Name>Server.h"
#include "<Name>Client.h"

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::<Name>;

namespace {

struct Inbound
{
	std::vector<unsigned char> payload;
	std::string replyDestination;
	std::string correlationId;
};

// Decode one channel message into payload, reply destination, and correlation id.
Inbound DecodeInbound(const unsigned char* /*data*/, std::size_t /*size*/)
{
	throw std::runtime_error("<Name>: implement DecodeInbound for this channel");
}

void WriteCapture(void* context, const byte* data, std::size_t size)
{
	auto* bytes = static_cast<std::vector<unsigned char>*>(context);
	bytes->insert(bytes->end(), data, data + size);
}

} // namespace

struct <Name>Server::State
{
	ClientConfig config;
	ProcessMessageFn process{ nullptr };
};

<Name>Server::~<Name>Server()
{
	stop();
}

void <Name>Server::configure(const char* jsonConfig, ProcessMessageFn processMessage)
{
	if (processMessage == nullptr) {
		throw std::runtime_error("<Name> consumer: processMessage is null");
	}
	ClientConfig config = LoadConfig("", 0, jsonConfig != nullptr ? jsonConfig : "");
	if (config.name.empty()) {
		config.name = "<Stem>";
	}
	if (!IsPluginName(config.name)) {
		throw std::runtime_error("<Name> consumer: \"name\" must be <Stem> or lib<Stem>");
	}

	auto state = std::make_shared<State>();
	state->config = std::move(config);
	state->process = processMessage;
	std::lock_guard<std::mutex> lock(stateMutex_);
	state_ = std::move(state);
}

void <Name>Server::start()
{
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
	}
	if (!state) {
		throw std::runtime_error("<Name> consumer: configure was not called");
	}
	stopRequested_.store(false);

	// Connect to state->config.host and state->config.port.
	// Subscribe to state->config.requestDestination.
	// When the channel delivers one copy to one consumer, join group "graft".
	// When it delivers a copy to every subscriber, do not share that destination.
	//
	// For each inbound message:
	//   Inbound inbound = DecodeInbound(...);
	//   if (inbound.replyDestination.empty()) continue; // one-way only when requested
	//   std::vector<unsigned char> response;
	//   const bool ok = state->process(inbound.payload.data(), inbound.payload.size(), WriteCapture, &response);
	//   if (!ok) {
	//     response = { 255 };
	//     const std::string error = "processMessage failed";
	//     response.insert(response.end(), error.begin(), error.end());
	//   }
	//   Publish response to inbound.replyDestination, repeating inbound.correlationId.
	// Stop when stopRequested_ is true, then close the connection.
	throw std::runtime_error("<Name>: implement start for this channel");
}

void <Name>Server::stop()
{
	stopRequested_.store(true);
	std::shared_ptr<State> state;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		state = state_;
		state_.reset();
	}
	(void)state;
	// Close the connection opened by start.
}

#if defined(_WIN32)
#define <NAME>_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define <NAME>_PLUGIN_EXPORT extern "C"
#endif

<NAME>_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer()
{
	return new <Name>Server();
}

<NAME>_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server)
{
	delete server;
}
