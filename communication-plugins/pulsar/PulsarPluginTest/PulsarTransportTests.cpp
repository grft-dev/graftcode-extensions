#include <gtest/gtest.h>

#include "PulsarClient.h"
#include "PulsarServer.h"
#include "TransportPluginAbi.h"
#include "TransportPulsar.h"

extern "C" GraftcodeGateway::IServer* CreateServer();
extern "C" void DestroyServer(GraftcodeGateway::IServer* server);
extern "C" TransportPluginChannel* CreateTransport(
    const char* ipAddress, unsigned short port, const char* configSource, char** errorMessage);
extern "C" void DestroyTransport(TransportPluginChannel* channel);
extern "C" void TransportFreeBuffer(void* buffer);

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Graftcode::Plugins::Pulsar::ParsePulsarConfig;
using Graftcode::Plugins::Pulsar::PulsarConfig;

bool EchoProcess(const byte* requestData,
                 std::size_t requestSize,
                 GraftcodeGateway::IServer::WriteResponseFn writeResponse,
                 void* writeContext) {
    if (writeResponse != nullptr) {
        writeResponse(writeContext, requestData, requestSize);
    }
    return true;
}

bool AcceptProcess(const byte*, std::size_t, GraftcodeGateway::IServer::WriteResponseFn, void*) {
    return true;
}

}  // namespace

TEST(PulsarConfig, AppliesDefaultsAliasesAndWrappedPlugin) {
    const PulsarConfig defaults = ParsePulsarConfig(R"({"name":"PulsarPlugin"})", true);
    EXPECT_EQ(defaults.serviceUrl, "pulsar://localhost:6650");
    EXPECT_EQ(defaults.requestTopic, "persistent://public/default/graft-requests");
    EXPECT_EQ(defaults.replyTopic, "persistent://public/default/graft-replies");
    EXPECT_EQ(defaults.rpcTimeoutMs, 30000);

    const PulsarConfig aliased = ParsePulsarConfig(
        R"({"name":"libPulsarPlugin","host":"broker.internal","queue":"persistent://public/default/q","replyQueue":"persistent://public/default/r","rpcTimeoutMs":1500})",
        true);
    EXPECT_EQ(aliased.name, "libPulsarPlugin");
    EXPECT_EQ(aliased.serviceUrl, "pulsar://broker.internal:6650");
    EXPECT_EQ(aliased.requestTopic, "persistent://public/default/q");
    EXPECT_EQ(aliased.replyTopic, "persistent://public/default/r");
    EXPECT_EQ(aliased.rpcTimeoutMs, 1500);

    const PulsarConfig explicitUrl = ParsePulsarConfig(
        R"({"name":"PulsarPlugin","serviceUrl":"pulsar://127.0.0.1:6650","host":"ignored"})",
        true);
    EXPECT_EQ(explicitUrl.serviceUrl, "pulsar://127.0.0.1:6650");

    const char* wrapped = R"({
        "configurations": {
            "graft.nuget.netapp": {
                "plugin": {
                    "name": "PulsarPlugin",
                    "serviceUrl": "pulsar://broker.internal:6650",
                    "requestTopic": "persistent://public/default/graft-requests-netcore"
                }
            }
        }
    })";
    const PulsarConfig nested = ParsePulsarConfig(wrapped, true);
    EXPECT_EQ(nested.name, "PulsarPlugin");
    EXPECT_EQ(nested.serviceUrl, "pulsar://broker.internal:6650");
    EXPECT_EQ(nested.requestTopic, "persistent://public/default/graft-requests-netcore");

    const char* runtimeWrapper = R"({
        "name": "graft.nuget.netapp",
        "host": "plugin|127.0.0.1:0",
        "plugin": {
            "name": "PulsarPlugin",
            "serviceUrl": "pulsar://127.0.0.1:6650",
            "host": "127.0.0.1",
            "requestTopic": "persistent://public/default/graft-requests-netcore"
        }
    })";
    const PulsarConfig runtime = ParsePulsarConfig(runtimeWrapper, true);
    EXPECT_EQ(runtime.name, "PulsarPlugin");
    EXPECT_EQ(runtime.serviceUrl, "pulsar://127.0.0.1:6650");
    EXPECT_EQ(runtime.requestTopic, "persistent://public/default/graft-requests-netcore");

    const PulsarConfig unnamed = ParsePulsarConfig(
        R"({"serviceUrl":"pulsar://127.0.0.1:6650","requestTopic":"persistent://public/default/graft-requests-netcore"})",
        true);
    EXPECT_EQ(unnamed.name, "PulsarPlugin");
}

TEST(PulsarServer, ConfigureValidatesNameWithoutConnecting) {
    PulsarServer server;
    EXPECT_NO_THROW(server.configure("{}", AcceptProcess));
    EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
    EXPECT_THROW(server.configure(R"({"name":"PulsarPlugin"})", nullptr), std::runtime_error);
    EXPECT_NO_THROW(server.configure(R"({"name":"PulsarPlugin"})", AcceptProcess));
    EXPECT_NO_THROW(server.configure(R"({"name":"libPulsarPlugin"})", AcceptProcess));
}

TEST(PulsarAbi, ConfigureDoesNotConnect) {
    GraftcodeGateway::IServer* server = CreateServer();
    ASSERT_NE(server, nullptr);
    EXPECT_NO_THROW(server->configure(R"({"name":"PulsarPlugin","serviceUrl":"pulsar://127.0.0.1:6650"})", AcceptProcess));
    DestroyServer(server);

    char* errorMessage = nullptr;
    TransportPluginChannel* transport = CreateTransport(
        "127.0.0.1",
        0,
        R"({"name":"PulsarPlugin","serviceUrl":"pulsar://127.0.0.1:6650"})",
        &errorMessage);
    ASSERT_NE(transport, nullptr) << (errorMessage != nullptr ? errorMessage : "");
    TransportFreeBuffer(errorMessage);
    DestroyTransport(transport);
}

TEST(PulsarTransport, SendCommandRejectsInvalidPayload) {
    TransportPulsar transport("127.0.0.1", 0, R"({"name":"PulsarPlugin"})");
    byte sample = 0x01;
    try {
        transport.SendCommand(nullptr, -1);
        FAIL() << "SendCommand should reject a negative length";
    } catch (const std::runtime_error& error) {
        EXPECT_STREQ(error.what(), "invalid Pulsar payload");
    }
    try {
        transport.SendCommand(nullptr, 8);
        FAIL() << "SendCommand should reject a null payload";
    } catch (const std::runtime_error& error) {
        EXPECT_STREQ(error.what(), "invalid Pulsar payload");
    }
    try {
        transport.SendCommand(&sample, -5);
        FAIL() << "SendCommand should reject a negative length";
    } catch (const std::runtime_error& error) {
        EXPECT_STREQ(error.what(), "invalid Pulsar payload");
    }
}

TEST(PulsarTransport, LiveEcho) {
    const char* live = std::getenv("PULSAR_LIVE");
    if (live == nullptr || std::string(live) != "1") {
        GTEST_SKIP() << "PULSAR_LIVE is not set; broker round-trip is opt-in";
    }

    const std::string suffix = std::to_string(
        static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string config =
        std::string(R"({"name":"PulsarPlugin","serviceUrl":"pulsar://127.0.0.1:6650","rpcTimeoutMs":30000,"requestTopic":"persistent://public/default/graft-requests-live-)") +
        suffix + R"(","replyTopic":"persistent://public/default/graft-replies-live-)" + suffix + "\"}";

    PulsarServer server;
    ASSERT_NO_THROW(server.configure(config.c_str(), EchoProcess));
    server.start();
    struct StopServer {
        PulsarServer& server;
        ~StopServer() { server.stop(); }
    } stopServer{server};

    const std::vector<byte> payload{'e', 'c', 'h', 'o', '\n', '\0', '!'};
    std::vector<byte> actual;
    std::exception_ptr failure;
    for (int attempt = 0; attempt < 20; ++attempt) {
        try {
            TransportPulsar transport("127.0.0.1", 6650, config.c_str());
            actual = transport.SendCommand(const_cast<byte*>(payload.data()), static_cast<int32_t>(payload.size()));
            failure = nullptr;
            break;
        } catch (const std::exception&) {
            failure = std::current_exception();
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
    EXPECT_EQ(actual, payload);
}
