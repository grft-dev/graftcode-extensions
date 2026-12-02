#include "WireServer.h"

#include "WireClient.h"
#include "WireNet.h"
#include "_common.h"

#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Wire;

namespace {

void WriteCapture(void* context, const byte* data, std::size_t size)
{
    auto* bytes = static_cast<std::vector<unsigned char>*>(context);
    bytes->insert(bytes->end(), data, data + size);
}

}

struct WireServer::State {
    ClientConfig config;
    ProcessMessageFn process{ nullptr };
};

struct WireServer::Run {
    Socket listen;
    Socket* active{ nullptr };
    std::mutex activeMutex;
    std::thread worker;
};

WireServer::WireServer() = default;

WireServer::~WireServer()
{
    stop();
}

void WireServer::configure(const char* jsonConfig, ProcessMessageFn processMessage)
{
    if (processMessage == nullptr) {
        throw std::runtime_error("Wire consumer: processMessage is null");
    }
    ClientConfig config = LoadConfig("", 0, jsonConfig != nullptr ? jsonConfig : "");
    if (config.name.empty()) {
        config.name = "WirePlugin";
    }
    if (!IsPluginName(config.name)) {
        throw std::runtime_error("Wire: \"name\" must be WirePlugin or libWirePlugin");
    }

    auto state = std::make_shared<State>();
    state->config = std::move(config);
    state->process = processMessage;
    std::lock_guard<std::mutex> lock(stateMutex_);
    state_ = std::move(state);
}

void WireServer::AcceptLoop(const std::shared_ptr<State>& state)
{
    while (!stopRequested_.load()) {
        if (!run_->listen.waitReadable(200)) {
            continue;
        }
        Socket client = run_->listen.Accept();
        if (!client.valid()) {
            break;
        }
        {
            std::lock_guard<std::mutex> lock(run_->activeMutex);
            run_->active = &client;
        }
        while (!stopRequested_.load()) {
            if (!client.waitReadable(200)) {
                continue;
            }
            Frame request;
            if (!client.readFrame(request)) {
                break;
            }
            std::vector<unsigned char> response;
            std::string failure;
            try {
                if (!state->process(request.payload.data(), request.payload.size(), WriteCapture, &response)) {
                    failure = "processMessage failed";
                }
            } catch (const std::exception& ex) {
                failure = ex.what();
            } catch (...) {
                failure = "processMessage failed";
            }
            if (!failure.empty()) {
                response.clear();
                response.push_back(255);
                response.insert(response.end(), failure.begin(), failure.end());
            }
            Frame reply;
            reply.correlationId = request.correlationId;
            reply.payload = std::move(response);
            try {
                client.writeFrame(reply);
            } catch (...) {
                break;
            }
        }
        {
            std::lock_guard<std::mutex> lock(run_->activeMutex);
            run_->active = nullptr;
        }
    }
}

void WireServer::start()
{
    std::shared_ptr<State> state;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        state = state_;
    }
    if (!state) {
        throw std::runtime_error("Wire consumer: configure was not called");
    }
    if (run_) {
        throw std::runtime_error("Wire server is already started");
    }
    stopRequested_.store(false);
    auto run = std::make_unique<Run>();
    run->listen = Socket::Listen(state->config.host, state->config.port);
    run_ = std::move(run);
    run_->worker = std::thread([this, state] { AcceptLoop(state); });
}

void WireServer::stop()
{
    stopRequested_.store(true);
    if (run_) {
        {
            std::lock_guard<std::mutex> lock(run_->activeMutex);
            if (run_->active != nullptr) {
                run_->active->interrupt();
            }
        }
        if (run_->worker.joinable()) {
            run_->worker.join();
        }
        run_.reset();
    }
    std::lock_guard<std::mutex> lock(stateMutex_);
    state_.reset();
}

#if defined(_WIN32)
#define WIRE_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define WIRE_PLUGIN_EXPORT extern "C"
#endif

WIRE_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer()
{
    return new WireServer();
}

WIRE_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server)
{
    delete server;
}
