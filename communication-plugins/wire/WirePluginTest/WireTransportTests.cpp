#include "WireClient.h"
#include "WireServer.h"
#include "TransportWire.h"
#include "TransportPluginAbi.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <string>
#include <vector>

extern "C" TransportPluginChannel* CreateTransport(
    const char* ipAddress, unsigned short port, const char* configSource, char** errorMessage);
extern "C" void DestroyTransport(TransportPluginChannel* channel);
extern "C" void TransportFreeBuffer(void* buffer);
extern "C" GraftcodeGateway::IServer* CreateServer();
extern "C" void DestroyServer(GraftcodeGateway::IServer* server);

namespace {

bool AcceptProcess(const unsigned char*, std::size_t, GraftcodeGateway::IServer::WriteResponseFn, void*)
{
    return true;
}

bool EchoProcess(
    const unsigned char* requestData,
    std::size_t requestSize,
    GraftcodeGateway::IServer::WriteResponseFn writeResponse,
    void* writeContext)
{
    if (writeResponse != nullptr) {
        writeResponse(writeContext, requestData, requestSize);
    }
    return true;
}

}

TEST(WireConfig, ReadsNestedPluginObject)
{
    const char* json = R"({
        "name": "graft.nuget.netapp",
        "host": "plugin|127.0.0.1:0",
        "configurations": {
            "graft.nuget.netapp": {
                "plugin": { "host": "127.0.0.1", "port": 5560 }
            }
        }
    })";
    const Graftcode::Plugins::Wire::ClientConfig config = Graftcode::Plugins::Wire::LoadConfig("", 0, json);
    EXPECT_EQ(config.host, "127.0.0.1");
    EXPECT_EQ(config.port, 5560);
    EXPECT_TRUE(config.name.empty());
}

TEST(WireSmoke, ConfigureAndCreateTransportDoNotConnect)
{
    Graftcode::Plugins::Wire::WireServer server;
    EXPECT_NO_THROW(server.configure("{}", AcceptProcess));
    EXPECT_THROW(server.configure(R"({"name":"OtherPlugin"})", AcceptProcess), std::runtime_error);
    EXPECT_THROW(server.configure(R"({"name":"WirePlugin"})", nullptr), std::runtime_error);

    GraftcodeGateway::IServer* created = CreateServer();
    ASSERT_NE(created, nullptr);
    EXPECT_NO_THROW(created->configure(
        R"({"name":"WirePlugin","host":"127.0.0.1","port":1,"requestDestination":"graft.smoke"})",
        AcceptProcess));
    DestroyServer(created);

    char* errorMessage = nullptr;
    TransportPluginChannel* channel = CreateTransport(
        "127.0.0.1",
        1,
        R"({"host":"127.0.0.1","port":1,"requestDestination":"graft.smoke"})",
        &errorMessage);
    ASSERT_NE(channel, nullptr) << (errorMessage != nullptr ? errorMessage : "");
    DestroyTransport(channel);
    TransportFreeBuffer(errorMessage);

    char* rejected = nullptr;
    TransportPluginChannel* bad = CreateTransport("127.0.0.1", 1, R"({"name":"OtherPlugin"})", &rejected);
    EXPECT_EQ(bad, nullptr);
    ASSERT_NE(rejected, nullptr);
    TransportFreeBuffer(rejected);
}

TEST(WireSmoke, SendCommandRejectsEmptyPayloadWithoutSending)
{
    Graftcode::Plugins::Wire::TransportWire transport("127.0.0.1", 1, R"({"name":"WirePlugin","host":"127.0.0.1","port":1})");
    byte sample = 0x01;
    EXPECT_THROW(transport.SendCommand(nullptr, -1), std::runtime_error);
    EXPECT_THROW(transport.SendCommand(nullptr, 0), std::runtime_error);
    EXPECT_THROW(transport.SendCommand(nullptr, 8), std::runtime_error);
    EXPECT_THROW(transport.SendCommand(&sample, -5), std::runtime_error);
    EXPECT_THROW(transport.SendCommand(&sample, 0), std::runtime_error);
}

TEST(WireLive, EchoOneSendCommand)
{
    const char* live = std::getenv("WIRE_LIVE");
    if (live == nullptr || std::string(live) != "1") {
        GTEST_SKIP() << "WIRE_LIVE is not set; local echo is opt-in";
    }

    const char* config =
        R"({"name":"WirePlugin","host":"127.0.0.1","port":45560,"rpcTimeoutMs":10000})";
    Graftcode::Plugins::Wire::WireServer server;
    ASSERT_NO_THROW(server.configure(config, EchoProcess));
    server.start();

    Graftcode::Plugins::Wire::TransportWire transport("127.0.0.1", 45560, config);
    byte payload[] = { 1, 2, 3 };
    const std::vector<byte> response = transport.SendCommand(payload, 3);
    EXPECT_EQ(response, (std::vector<byte>{ 1, 2, 3 }));
    server.stop();
}
