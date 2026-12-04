# Mosquitto Plugin

This plugin carries Graftcode Gateway calls over MQTT 5.0. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds nlohmann/json `v3.12.0` into the plugin. The MQTT 5.0 codec (CONNECT, CONNACK, SUBSCRIBE, SUBACK, PUBLISH, PUBACK, PINGREQ, PINGRESP) is implemented in-process. There is no `libmosquitto` and no vcpkg manifest. The broker connection is plaintext TCP, without TLS.

The release archive contains only the plugin shared library (`MosquittoPlugin.dll`, `libMosquittoPlugin.so`, or `libMosquittoPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin.

`TransportSendCommand` may run concurrently on one connection. Publishes use QoS 1. Graft request/reply uses two MQTT 5 properties:

- `response-topic` (identifier `0x08`) is the topic where the gateway publishes the response.
- `correlation-data` (identifier `0x09`) matches a response to the call that produced it.

1. The gateway subscribes to `requestTopic` (default `graft/requests`).
2. The client subscribes to `replyTopic` (default `graft/replies`) and publishes the graft bytes with `response-topic` and `correlation-data`.
3. The gateway runs `processMessage` and publishes the response to `response-topic`, repeating `correlation-data`.
4. A shared reply topic delivers a copy of every response to every subscriber. `PendingReplies` wakes only the call whose correlation id matches. `rpcTimeoutMs` defaults to `30000`.

MQTT without a shared subscription delivers a copy of each message to every subscriber. Two gateways on the same request topic both run the call. Give each gateway its own request topic (`graft/requests/netcore`, `graft/requests/python`) when more than one `gg` is running. The reply topic may be shared or separate. There is no one-way mode.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/mosquitto

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/mosquitto/build/MosquittoPlugin/MosquittoPlugin.dll` — config `"name": "MosquittoPlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/mosquitto/build/MosquittoPlugin/libMosquittoPlugin.so` or `.dylib` — config `"name": "libMosquittoPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

Mosquitto 2 does not open a listener until a config file tells it to. `communication-plugin-samples/mosquitto/mosquitto.conf` is:

```
listener 1883
allow_anonymous true
```

```powershell
docker run -d --name graftcode-mosquitto -p 1883:1883 -v "${PWD}/mosquitto.conf:/mosquitto/config/mosquitto.conf:ro" eclipse-mosquitto:2
```

Run that command from `communication-plugin-samples/mosquitto`, or use the compose sample:

```powershell
cd communication-plugin-samples/mosquitto
.\run.ps1
```

The image is `eclipse-mosquitto:2`. The host port is `1883`.

## Gateway

`pluginConfig.json`:

```json
{
  "name": "MosquittoPlugin",
  "host": "localhost",
  "port": 1883,
  "requestTopic": "graft/requests",
  "replyTopic": "graft/replies",
  "rpcTimeoutMs": 30000
}
```

`queue` is an alias of `requestTopic`. `replyQueue` is an alias of `replyTopic`. When both are set, `requestTopic` and `replyTopic` win. `username` and `password` are optional; leave them out for an anonymous broker.

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

The compose sample starts three gateways on `graft/requests` and publishes the first gateway on `10308` (WebSocket) and `10408` (Graft Vision). Because the broker copies each publish to every subscriber, each of those three gateways runs the call. For a single execution, run one gateway, or give each gateway its own request topic.

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `1883` match [communication-plugin-samples/mosquitto](../../communication-plugin-samples/mosquitto).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "MosquittoPlugin",
        "host": "localhost",
        "port": 1883,
        "requestTopic": "graft/requests",
        "replyTopic": "graft/replies",
        "rpcTimeoutMs": 30000
      }
    }
  }
}
```

```csharp
using Hypertube.Netcore.Sdk;
using Hypertube.Netcore.Sdk.Configuration;

RuntimeBridge.AddConfig(ConfigPriority.User, configJsonOrPathToFile);
var rtmCtx = RuntimeBridge.InitializeRC("graft.nuget.netapp");
var result = rtmCtx.GetType("netapp.Calculator").CreateInstance()
    .InvokeInstanceMethod("Add", 1, 2).Execute().GetValue();
```

`AddConfig` accepts a JSON string, a path to a JSON file, or the name of an environment variable holding either. The key under `configurations` must match the name passed to `InitializeRC`. Load one plugin config per process.

## Configuration reference

| Field | Required | Description |
|-------|----------|-------------|
| `name` | yes | `MosquittoPlugin` or `libMosquittoPlugin`. |
| `host` | no | Broker hostname. Default `localhost`. |
| `port` | no | MQTT port. Default `1883`. |
| `requestTopic` | no | Gateway subscription. Default `graft/requests`. `queue` is an alias; `requestTopic` wins when both are set. |
| `replyTopic` | no | Client subscription, sent as `response-topic`. Default `graft/replies`. `replyQueue` is an alias; `replyTopic` wins when both are set. |
| `username` | no | MQTT username. Empty means anonymous. |
| `password` | no | MQTT password. Requires `username`. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |

## Tests

Smoke tests do not need a broker. A live echo (one `SendCommand`) runs only when `MOSQUITTO_LIVE=1` and a broker is already listening on `127.0.0.1:1883`. The CI workflow does not start a broker.
