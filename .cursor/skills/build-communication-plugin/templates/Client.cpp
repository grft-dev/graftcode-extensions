// Replace <Name> and <Stem> before saving this as
// communication-plugins/<id>/<Stem>/<Name>Client.cpp.
// This file is a template, not a build input.
//
// Implement Connect, Publish, and the receive loop for this channel. Keep
// LoadConfig, the 255 error prefix, and PendingReplies as written here.
// Set kDefaultPort to the channel's default port.

#include "<Name>Client.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>

using namespace Graftcode::Plugins::<Name>;

namespace {

constexpr unsigned short kDefaultPort = 0;
constexpr char kDefaultRequestDestination[] = "graft.requests";

std::string ReadFile(const std::string& path)
{
	std::ifstream file(path);
	if (!file) {
		throw std::runtime_error("<Name>: cannot read config file");
	}
	std::ostringstream buffer;
	buffer << file.rdbuf();
	return buffer.str();
}

void RejectTls(const nlohmann::json& node)
{
	const auto tls = node.find("tls");
	if (tls != node.end() && tls->is_boolean() && tls->get<bool>()) {
		throw std::runtime_error("<Name>: TLS is not supported");
	}
	const auto url = node.find("url");
	if (url != node.end() && url->is_string()) {
		const std::string text = url->get<std::string>();
		if (text.rfind("tls", 0) == 0) {
			throw std::runtime_error("<Name>: TLS is not supported");
		}
	}
}

void ReadFields(const nlohmann::json& node, ClientConfig& config)
{
	if (!node.is_object()) {
		throw std::runtime_error("<Name>: config must be a JSON object");
	}
	RejectTls(node);
	const auto name = node.find("name");
	if (name != node.end()) {
		if (!name->is_string()) {
			throw std::runtime_error("<Name>: \"name\" must be a string");
		}
		config.name = name->get<std::string>();
	}
	const auto host = node.find("host");
	if (host != node.end() && host->is_string()) {
		config.host = host->get<std::string>();
	}
	const auto port = node.find("port");
	if (port != node.end() && port->is_number_integer()) {
		config.port = static_cast<unsigned short>(port->get<int>());
	}
	const auto timeout = node.find("rpcTimeoutMs");
	if (timeout != node.end() && timeout->is_number_integer() && timeout->get<int>() > 0) {
		config.rpcTimeoutMs = static_cast<std::uint32_t>(timeout->get<int>());
	}
	const auto request = node.find("requestDestination");
	if (request != node.end() && request->is_string() && !request->get<std::string>().empty()) {
		config.requestDestination = request->get<std::string>();
	}
	const auto reply = node.find("replyDestination");
	if (reply != node.end() && reply->is_string()) {
		config.replyDestination = reply->get<std::string>();
	}
}

} // namespace

bool Graftcode::Plugins::<Name>::IsPluginName(const std::string& name)
{
	return name == "<Stem>" || name == "lib<Stem>";
}

ClientConfig Graftcode::Plugins::<Name>::LoadConfig(
	const std::string& ipAddress,
	unsigned short port,
	const std::string& configSource)
{
	ClientConfig config;
	config.requestDestination = kDefaultRequestDestination;
	config.rpcTimeoutMs = 30000;

	if (!configSource.empty()) {
		const std::string text = configSource.front() == '{' ? configSource : ReadFile(configSource);
		ReadFields(nlohmann::json::parse(text), config);
	}

	if (!config.name.empty() && !IsPluginName(config.name)) {
		throw std::runtime_error("<Name>: \"name\" must be <Stem> or lib<Stem>");
	}
	if (config.host.empty()) {
		config.host = ipAddress.empty() ? "localhost" : ipAddress;
	}
	if (config.port == 0) {
		config.port = port == 0 ? kDefaultPort : port;
	}
	return config;
}

<Name>Client::<Name>Client(std::string host, unsigned short port, std::string configSource)
	: config_(LoadConfig(std::move(host), port, std::move(configSource)))
{
	if (config_.name.empty()) {
		config_.name = "<Stem>";
	}
}

<Name>Client::~<Name>Client()
{
	pending_.Close("<Name> client stopped");
}

std::vector<unsigned char> <Name>Client::Call(const unsigned char* data, std::size_t size)
{
	EnsureConnected();

	// One id per in-flight call. The receive loop completes this id.
	const std::string correlationId = std::to_string(
		std::chrono::steady_clock::now().time_since_epoch().count());
	auto ticket = pending_.Register(correlationId);

	const std::string replyDestination = config_.replyDestination.empty()
		? correlationId
		: config_.replyDestination;
	Publish(config_.requestDestination, replyDestination, correlationId, data, size);

	std::vector<unsigned char> response;
	if (!ticket.Wait(std::chrono::milliseconds(config_.rpcTimeoutMs), response)) {
		throw std::runtime_error(
			"<Name> RPC timed out after " + std::to_string(config_.rpcTimeoutMs) + " ms");
	}
	return response;
}

void <Name>Client::EnsureConnected()
{
	if (connected_) {
		return;
	}
	// Connect to config_.host and config_.port. Subscribe to the reply
	// destination. The receive loop calls pending_.Complete(correlationId, payload)
	// or pending_.Fail(correlationId, reason). Do not connect from the constructor.
	throw std::runtime_error("<Name>: implement Connect for this channel");
}

void <Name>Client::Publish(
	const std::string& requestDestination,
	const std::string& replyDestination,
	const std::string& correlationId,
	const unsigned char* data,
	std::size_t size)
{
	(void)requestDestination;
	(void)replyDestination;
	(void)correlationId;
	(void)data;
	(void)size;
	throw std::runtime_error("<Name>: implement Publish for this channel");
}
