# NSQ Plugin

This plugin carries Graftcode Gateway calls over [nsqd](https://nsq.io/) (TCP protocol `V2`). It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds nlohmann/json `v3.12.0` into the plugin. The nsqd TCP client runs in-process; there is no third-party NSQ library and no vcpkg manifest. HTTP port `4151` is not used.

The release archive contains only the plugin shared library (`NsqPlugin.dll`, `libNsqPlugin.so`, or `libNsqPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin.

Each side keeps one TCP connection. `TransportSendCommand` may run concurrently: replies are matched by correlation id. The connection identifies itself with the four bytes `  V2` (two spaces and `V2`). After that, commands are `SUB`, `RDY`, `FIN`, `PUB`, and `NOP`, and nsqd replies with size-prefixed frames.

Request/reply uses one message per call:

1. The message body is `correlation-id\nreply-topic\n` followed by the graft bytes. Those bytes may contain newlines and NUL bytes.
2. The client `PUB`s that body to the request topic (`graft_requests` by default) and `SUB`s its own reply topic, `graft_replies_<instance>`, on channel `graft`, with `RDY 1`.
3. The gateway `SUB`s the request topic on channel `gg` (competing consumers share that channel), `RDY 1`, runs `processMessage`, `PUB`s the response to the reply topic from the header, and `FIN`s the request.
4. The client waits until that correlation id arrives, `FIN`s the reply, or `rpcTimeoutMs` elapses (default `30000`).

`NOP` is sent when the connection has been silent for longer than half of `rpcTimeoutMs`, and also in answer to an nsqd `_heartbeat_`, so nsqd does not drop the client. Topic and channel names are 1 to 64 characters from `[A-Za-z0-9_-]` and do not contain dots. A topic is created on the first `PUB` or `SUB`. There is no one-way mode.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/nsq

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/nsq/build/NsqPlugin/NsqPlugin.dll` — config `"name": "NsqPlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/nsq/build/NsqPlugin/libNsqPlugin.so` or `.dylib` — config `"name": "libNsqPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

`communication-plugins/nsq/Dockerfile` is `nsqio/nsq` with command `/nsqd` (TCP `4150`, HTTP `4151`).

```bash
docker build -t graftcode-nsqd .
docker run -d --name graftcode-nsqd -p 4150:4150 -p 4151:4151 graftcode-nsqd
```

Or directly:

```bash
docker run -d --name graftcode-nsqd -p 4150:4150 -p 4151:4151 nsqio/nsq /nsqd
```

The compose sample is in [`communication-plugin-samples/nsq`](../../communication-plugin-samples/nsq). It starts nsqd and three Gateway processes on topic `graft_requests`, channel `gg`.

## Gateway

`pluginConfig.json`:

```json
{
  "name": "NsqPlugin",
  "host": "localhost",
  "port": 4150,
  "requestTopic": "graft_requests",
  "rpcTimeoutMs": 30000
}
```

`queue` is an alias of `requestTopic`. The gateway channel is always `gg`.

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `4150` match [communication-plugin-samples/nsq](../../communication-plugin-samples/nsq).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "NsqPlugin",
        "host": "localhost",
        "port": 4150,
        "requestTopic": "graft_requests",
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
| `name` | yes | `NsqPlugin` or `libNsqPlugin`. |
| `host` | no | nsqd hostname. Default `localhost`. |
| `port` | no | nsqd TCP port. Default `4150`. |
| `requestTopic` | no | Request topic. Default `graft_requests`. `queue` is an alias; `requestTopic` wins when both are set. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. A silent connection sends `NOP` after half of this. |

## Tests

Smoke tests do not need a broker. A live echo (one `SendCommand`, request message `FIN`'d) runs only when `NSQ_LIVE=1` and nsqd is already listening on `127.0.0.1:4150`. The CI workflow does not start nsqd.
