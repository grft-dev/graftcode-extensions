# Bull Plugin

This plugin carries Graftcode Gateway calls over Redis lists named in the Bull convention (`bull:<queue>:wait`). It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds nlohmann/json `v3.12.0` into the plugin. RESP2 (`RPUSH`, `BLPOP`) is implemented in-process against Redis 7. There is no third-party Redis client and no vcpkg manifest.

The release archive contains only the plugin shared library (`BullPlugin.dll`, `libBullPlugin.so`, or `libBullPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin.

Both ends of the RPC are this plugin. A Node.js Bull worker is not the other side. The list name follows Bull so the key is readable next to real Bull queues; the body is graft bytes, not a Bull job.

The client pushes on one TCP connection and blocks for replies on another, because `BLPOP` occupies the connection. `TransportSendCommand` may run concurrently: replies are matched by correlation id.

Request/reply uses one Redis list entry per call:

1. The body is `correlation-id\nreply-list\n` followed by the graft bytes. Those bytes may contain newlines and NUL bytes. `reply-list` is the Redis key, not the queue name.
2. The client `RPUSH`es that body onto `bull:<requestQueue>:wait` (`bull:graft.requests:wait` by default).
3. Each client `BLPOP`s its own reply list, `bull:graft.replies.<instance>:wait`.
4. The gateway `BLPOP`s the request list, runs `processMessage`, and `RPUSH`es the response onto the reply list from the header.
5. The client waits until that correlation id arrives, or `rpcTimeoutMs` elapses (default `30000`).

`BLPOP` takes a timeout in whole seconds. The plugin truncates `rpcTimeoutMs` to seconds. `BLPOP` with `0` waits forever, so a truncated timeout of zero seconds is sent as `1`. An omitted or zero `rpcTimeoutMs` stays `30000` (30 seconds). There is no password and no one-way mode. Redis must accept connections without `AUTH`.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/bull

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/bull/build/BullPlugin/BullPlugin.dll` — config `"name": "BullPlugin"`. With the Visual Studio generator the DLL is under `Release/`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/bull/build/BullPlugin/libBullPlugin.so` or `.dylib` — config `"name": "libBullPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

`communication-plugins/bull/Dockerfile` is `redis:7-alpine` (port `6379`, no password). Protected mode is off so other containers can connect.

```bash
docker build -t graftcode-bull-redis .
docker run -d --name graftcode-bull-redis -p 6379:6379 graftcode-bull-redis
```

Or directly:

```bash
docker run -d --name graftcode-bull-redis -p 6379:6379 redis:7-alpine redis-server --protected-mode no
```

The compose sample is in [`communication-plugin-samples/bull`](../../communication-plugin-samples/bull). Three Gateway processes share `graft.requests` (Redis list `bull:graft.requests:wait`).

## Gateway

`pluginConfig.json`:

```json
{
  "name": "BullPlugin",
  "host": "localhost",
  "port": 6379,
  "requestQueue": "graft.requests",
  "rpcTimeoutMs": 30000
}
```

`queue` is an alias of `requestQueue`. `requestQueue` wins when both are set.

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `6379` match [communication-plugin-samples/bull](../../communication-plugin-samples/bull).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "BullPlugin",
        "host": "localhost",
        "port": 6379,
        "requestQueue": "graft.requests",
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
| `name` | yes | `BullPlugin` or `libBullPlugin`. |
| `host` | no | Redis hostname. Default `localhost`. |
| `port` | no | Redis port. Default `6379`. |
| `requestQueue` | no | Queue name. Default `graft.requests`. The Redis list is `bull:<requestQueue>:wait`. `queue` is an alias; `requestQueue` wins when both are set. |
| `rpcTimeoutMs` | no | Client wait for a matching reply, in milliseconds. Default `30000`. `BLPOP` uses that value truncated to whole seconds, and at least 1 second. |

End-to-end pairs use `graft.requests.netcore` and `graft.requests.python`, which are the lists `bull:graft.requests.netcore:wait` and `bull:graft.requests.python:wait`.

## Tests

Smoke tests do not need Redis. A live echo (one `SendCommand`) runs only when `BULL_LIVE=1` and Redis 7 is already listening on `127.0.0.1:6379`. The CI workflow does not start Redis.
