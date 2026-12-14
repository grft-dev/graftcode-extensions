# RabbitMQ Plugin

This plugin carries Graftcode Gateway calls over RabbitMQ (AMQP 0-9-1). It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds [AMQP-CPP](https://github.com/CopernicaMarketingSoftware/AMQP-CPP) `v4.3.27` and nlohmann/json `v3.12.0` into the plugin. There is no vcpkg manifest.

The release archive contains only the plugin shared library (`RabbitmqPlugin.dll`, `libRabbitmqPlugin.so`, or `libRabbitmqPlugin.dylib`). AMQP-CPP is linked into that library. On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install OpenSSL, curl, zlib, or another runtime for this plugin.

Request/reply uses AMQP properties:

- The client declares a private exclusive, auto-delete reply queue and sets `correlation-id` and `reply-to` to that queue.
- The gateway publishes the response to `reply-to` and echoes `correlation-id`.
- Each client has its own reply queue. Clients do not share one.

The request queue must already exist. The client creates the reply queue; do not create one. A request without `reply-to` is acknowledged and no response is published. Set `oneWay` to `true` on both sides to publish without waiting for a reply. `user` is required. Set `port` to `5672` for the Docker image below; an omitted port is `0` and does not connect. An empty `vhost` means `/`. `rpcTimeoutMs` defaults to `30000` on the client.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/rabbitmq

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/rabbitmq/build/RabbitmqPlugin/RabbitmqPlugin.dll` — config `"name": "RabbitmqPlugin"`. AMQP-CPP and the VC++ runtime are linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/rabbitmq/build/RabbitmqPlugin/libRabbitmqPlugin.so` or `.dylib` — config `"name": "RabbitmqPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

`communication-plugins/rabbitmq/Dockerfile` is `rabbitmq:4-management` (AMQP `5672`, management UI `15672`).

```bash
docker build -t graftcode-rabbitmq .
docker run -d --name graftcode-rabbitmq -p 5672:5672 -p 15672:15672 graftcode-rabbitmq
```

Create `myqueue`. Each client declares its own exclusive reply queue and names it in `reply-to`, so no reply queue needs to be created.

Management UI at `http://localhost:15672` (`guest` / `guest`): **Queues and Streams** → **Add a new queue**.

Or:

```bash
docker exec -it graftcode-rabbitmq rabbitmqadmin declare queue name=myqueue durable=true
```

## Gateway

`pluginConfig.json`:

```json
{
  "name": "RabbitmqPlugin",
  "host": "localhost",
  "port": 5672,
  "queue": "myqueue",
  "user": "guest",
  "password": "guest",
  "vhost": "/",
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\PhysicsCalculator.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET or Java with the Hypertube SDK (see [Client configuration](#client-configuration)).

## One-way calls

Set `"oneWay": true` on both sides. The client omits `reply-to` and does not wait. The gateway processes the request and acks it without publishing a reply. A reply queue is not required.

```json
{
  "name": "RabbitmqPlugin",
  "host": "localhost",
  "port": 5672,
  "queue": "myqueue",
  "user": "guest",
  "password": "guest",
  "vhost": "/",
  "oneWay": true
}
```

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Port `5673` and user `graftcode` match [communication-plugin-samples/rabbitmq](../../communication-plugin-samples/rabbitmq). The standalone broker above uses `5672` and `guest`.

`Run-PluginPairs.ps1 -Plugin rabbitmq` uses [communication-plugin-samples/e2e/rabbitmq](../../communication-plugin-samples/e2e/rabbitmq): image `rabbitmq:4-management`, host port `5672`, user `guest` / `guest`. That matches the standalone broker, not the sample (`5673`, `graftcode`). The harness declares queues `graft.requests.netcore` and `graft.requests.python` so the two `gg` processes do not share a request queue. The client still creates its own reply queue. `guest` is allowed off loopback in that compose file, because a published Docker port is not a loopback connection.

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "RabbitmqPlugin",
        "host": "localhost",
        "port": 5673,
        "queue": "myqueue",
        "user": "graftcode",
        "password": "graftcode",
        "vhost": "/",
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

A Java client uses the same plugin object. Put the directory that contains the plugin library on `PATH` on Windows and on `LD_LIBRARY_PATH` on Linux and macOS. `name` stays `RabbitmqPlugin`.

```java
import com.hypertube.sdk.RuntimeBridge;
import com.hypertube.sdk.configuration.ConfigPriority;

RuntimeBridge.addConfig(ConfigPriority.User, configJsonOrPathToFile);
var rtmCtx = RuntimeBridge.initializeRC("graft.nuget.netapp");
var result = rtmCtx.getType("netapp.Calculator").createInstance()
    .invokeInstanceMethod("Add", 1, 2).execute().getValue();
```

On Windows, `PATH` must include the folder that holds `RabbitmqPlugin.dll`. On Linux and macOS, `LD_LIBRARY_PATH` must include the folder that holds `libRabbitmqPlugin.so` or `libRabbitmqPlugin.dylib`.

`AddConfig` accepts a JSON string, a path to a JSON file, or the name of an environment variable holding either. The key under `configurations` must match the name passed to `InitializeRC`. Load one plugin config per process.

## Configuration reference

| Field | Required | Description |
|-------|----------|-------------|
| `name` | yes | Plugin stem, `RabbitmqPlugin`, on every operating system. The loader opens `RabbitmqPlugin.dll`, `libRabbitmqPlugin.so`, or `libRabbitmqPlugin.dylib`. |
| `host` | yes | Broker hostname. |
| `port` | yes | AMQP port. `5672` for the Docker image. |
| `queue` | yes | Request queue. |
| `user` | yes | AMQP username. |
| `password` | no | AMQP password. |
| `vhost` | no | Virtual host. Empty means `/`. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. Ignored when `oneWay` is `true`. |
| `oneWay` | no | Skip the reply. Default `false`. |
| `reconnect` | no | After the broker drops the connection, the consumer connects again. Default `true`. `false` logs the reason once and returns from the consumer. |
| `reconnectDelayMs` | no | Milliseconds to wait before the next connection attempt. Default `2000`. |
