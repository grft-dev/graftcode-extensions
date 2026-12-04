# ActiveMQ Plugin

This plugin carries Graftcode Gateway calls over ActiveMQ using STOMP 1.2 on TCP. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. The STOMP parser lives in the plugin process. CMake FetchContent builds nlohmann/json `v3.12.0` into the plugin. There is no vcpkg manifest and no AMQP library. RabbitMQ remains the only AMQP 0-9-1 plugin in this repository.

The release archive contains only the plugin shared library (`ActivemqPlugin.dll`, `libActivemqPlugin.so`, or `libActivemqPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required.

Request/reply uses STOMP frames. `ack` is `auto`.

1. The gateway sends `CONNECT`, then `SUBSCRIBE` to `/queue/<queue>` (default `/queue/graft.requests`).
2. The client `SUBSCRIBE`s to `/queue/graft.replies.<instance>` and `SEND`s the graft bytes with `correlation-id`, `reply-to`, and `content-length`.
3. The gateway calls `processMessage` and `SEND`s the response to `reply-to`, echoing `correlation-id`.
4. `content-length` carries the binary graft payload, so NUL bytes in the body are preserved. The client waits up to `rpcTimeoutMs` (default `30000`).

`queue` is the queue name without the `/queue/` prefix. The plugin adds that prefix. `SEND` sets `destination-type:ANYCAST` and `SUBSCRIBE` sets `subscription-type:ANYCAST`, so Artemis (whose default STOMP acceptor has no `anycastPrefix`) treats the destination as a queue. Brokers that ignore unknown headers still see `/queue/<name>`. Queues are created on the first `SEND` when the broker auto-creates addresses.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/activemq

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Smoke tests do not need a broker. A live echo (`ActivemqLive.EchoOneSendCommand`) runs only when `ACTIVEMQ_LIVE=1` and a broker is already listening on `127.0.0.1:61613` with user `admin` / password `admin`.

Output:

- Windows: `communication-plugins/activemq/build/ActivemqPlugin/ActivemqPlugin.dll` — config `"name": "ActivemqPlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/activemq/build/ActivemqPlugin/libActivemqPlugin.so` or `.dylib` — config `"name": "libActivemqPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

Compose files are in [`communication-plugin-samples/activemq`](../../communication-plugin-samples/activemq). The image is `apache/activemq-artemis:2.37.0`. The [2.37.0 Docker documentation](https://artemis.apache.org/components/artemis/documentation/2.37.0/docker.html) defines `ARTEMIS_USER` and `ARTEMIS_PASSWORD` (image defaults `artemis` / `artemis`). The sample sets both to `admin`. `artemis create` adds the STOMP acceptor on `61613` (`artemis-cli/.../etc/stomp-acceptor.txt` in the 2.37.0 tag). The sample publishes that port.

```powershell
cd ../../communication-plugin-samples/activemq
.\run.ps1
```

The end-to-end harness uses the same broker on `127.0.0.1:61613` with queues `graft.requests.netcore` and `graft.requests.python`.

## Gateway

`pluginConfig.json`:

```json
{
  "name": "ActivemqPlugin",
  "host": "localhost",
  "port": 61613,
  "queue": "graft.requests",
  "user": "admin",
  "password": "admin",
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\PhysicsCalculator.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. `localhost:61613` and `admin` / `admin` match [communication-plugin-samples/activemq](../../communication-plugin-samples/activemq).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "ActivemqPlugin",
        "host": "localhost",
        "port": 61613,
        "queue": "graft.requests",
        "user": "admin",
        "password": "admin",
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
| `name` | yes | Plugin library name without extension. `ActivemqPlugin` or `libActivemqPlugin`. |
| `host` | no | Broker hostname. Default `localhost`. |
| `port` | no | STOMP port. Default `61613`. |
| `queue` | no | Request queue name without `/queue/`. Default `graft.requests`. |
| `user` | no | STOMP `login`. Default `admin`. |
| `password` | no | STOMP `passcode`. Default `admin`. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |
