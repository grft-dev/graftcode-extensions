#include "WireClient.h"

#include "WireNet.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace Graftcode::Plugins::Wire {
namespace {

constexpr unsigned short kDefaultPort = 5560;

std::string ReadFile(const std::string& path)
{
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("Wire: cannot read config file");
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

void RejectTls(const nlohmann::json& node)
{
    const auto tls = node.find("tls");
    if (tls != node.end() && tls->is_boolean() && tls->get<bool>()) {
        throw std::runtime_error("Wire: TLS is not supported");
    }
    const auto url = node.find("url");
    if (url != node.end() && url->is_string()) {
        const std::string text = url->get<std::string>();
        if (text.rfind("tls", 0) == 0) {
            throw std::runtime_error("Wire: TLS is not supported");
        }
    }
}

void ReadFields(const nlohmann::json& node, ClientConfig& config)
{
    if (!node.is_object()) {
        throw std::runtime_error("Wire: config must be a JSON object");
    }
    RejectTls(node);
    const auto name = node.find("name");
    if (name != node.end()) {
        if (!name->is_string()) {
            throw std::runtime_error("Wire: \"name\" must be a string");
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

const nlohmann::json* SelectConfig(const nlohmann::json& root)
{
    if (root.contains("configurations") && root["configurations"].is_object()) {
        for (auto it = root["configurations"].begin(); it != root["configurations"].end(); ++it) {
            if (!it->is_object() || !it->contains("plugin") || !(*it)["plugin"].is_object()) {
                continue;
            }
            return &(*it)["plugin"];
        }
    }
    if (root.contains("plugin") && root["plugin"].is_object()) {
        const auto name = root.find("name");
        const bool parentIsLibrary = name != root.end() && name->is_string() && IsPluginName(name->get<std::string>());
        if (!parentIsLibrary) {
            return &root["plugin"];
        }
    }
    return &root;
}

}

struct WireClient::Session {
    Socket socket;
    std::thread reader;
};

bool IsPluginName(const std::string& name)
{
    return name == "WirePlugin" || name == "libWirePlugin";
}

ClientConfig LoadConfig(const std::string& ipAddress, unsigned short port, const std::string& configSource)
{
    ClientConfig config;
    config.rpcTimeoutMs = 30000;

    if (!configSource.empty()) {
        const std::string text = configSource.front() == '{' ? configSource : ReadFile(configSource);
        const nlohmann::json root = nlohmann::json::parse(text);
        ReadFields(*SelectConfig(root), config);
    }

    if (!config.name.empty() && !IsPluginName(config.name)) {
        throw std::runtime_error("Wire: \"name\" must be WirePlugin or libWirePlugin");
    }
    if (config.host.empty()) {
        config.host = ipAddress.empty() ? "localhost" : ipAddress;
    }
    if (config.port == 0) {
        config.port = port == 0 ? kDefaultPort : port;
    }
    return config;
}

WireClient::WireClient(std::string host, unsigned short port, std::string configSource)
    : config_(LoadConfig(std::move(host), port, std::move(configSource)))
{
    if (config_.name.empty()) {
        config_.name = "WirePlugin";
    }
}

WireClient::~WireClient()
{
    stopping_.store(true);
    std::shared_ptr<Session> session;
    {
        std::lock_guard<std::mutex> lock(connectMutex_);
        session = session_;
    }
    if (session) {
        session->socket.interrupt();
        if (session->reader.joinable()) {
            session->reader.join();
        }
    }
    pending_.Close("Wire client stopped");
}

void WireClient::EnsureConnected()
{
    if (stopping_.load()) {
        throw std::runtime_error("Wire client stopped");
    }
    std::lock_guard<std::mutex> lock(connectMutex_);
    if (session_) {
        return;
    }
    Socket::Startup();
    auto session = std::make_shared<Session>();
    session->socket = Socket::Connect(config_.host, config_.port);
    session_ = session;
    session_->reader = std::thread([this, session] { ReadLoop(); });
}

void WireClient::ReadLoop()
{
    while (!stopping_.load()) {
        Frame frame;
        if (!session_->socket.readFrame(frame)) {
            pending_.FailAll("Wire connection closed");
            break;
        }
        pending_.Complete(frame.correlationId, std::move(frame.payload));
    }
}

void WireClient::Publish(const std::string& correlationId, const unsigned char* data, std::size_t size)
{
    Frame frame;
    frame.correlationId = correlationId;
    if (data != nullptr && size > 0) {
        frame.payload.assign(data, data + size);
    }
    std::lock_guard<std::mutex> lock(writeMutex_);
    session_->socket.writeFrame(frame);
}

std::vector<unsigned char> WireClient::Call(const unsigned char* data, std::size_t size)
{
    EnsureConnected();

    static std::atomic_uint64_t nextId{ 1 };
    const std::string correlationId = std::to_string(nextId.fetch_add(1, std::memory_order_relaxed));
    auto ticket = pending_.Register(correlationId);
    Publish(correlationId, data, size);

    std::vector<unsigned char> response;
    if (!ticket.Wait(std::chrono::milliseconds(config_.rpcTimeoutMs), response)) {
        throw std::runtime_error("Wire RPC timed out after " + std::to_string(config_.rpcTimeoutMs) + " ms");
    }
    return response;
}

}
