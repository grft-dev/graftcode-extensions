# Crossbar Plugin

This plugin carries Graftcode Gateway calls over a Crossbar.io router (WAMP JSON on WebSocket). It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds nlohmann/json `v3.12.0` into the plugin. The WebSocket client and the WAMP subset (`HELLO`, `WELCOME`, `REGISTER`, `REGISTERED`, `CALL`, `INVOCATION`, `YIELD`, `RESULT`, `ERROR`) are implemented in-process. There is no `libwamp` and no vcpkg manifest.

The release archive contains only the plugin shared library (`CrossbarPlugin.dll`, `libCrossbarPlugin.so`, or `libCrossbarPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin.

JSON cannot carry raw graft bytes, so each side base64-encodes the payload in WAMP kwargs under `payload`.

Request/reply:

1. The gateway connects to `ws://host:port/path` (default `ws://localhost:8080/ws`), joins `realm` as a callee, and `REGISTER`s `procedure` (default `graft.invoke`). Registrations use invoke policy `roundrobin`, so several gateways can share one procedure.
2. The client joins the same realm as a caller and sends `CALL` with kwargs `payload` set to the base64 request.
3. The router delivers `INVOCATION`. The gateway decodes `payload`, runs `processMessage`, and answers with `YIELD` whose kwargs `payload` is the base64 response. A failed invocation is a WAMP `ERROR`, which fails `SendCommand`.
4. The client matches `RESULT` to the call by the WAMP request id. `TransportSendCommand` may run concurrently on one channel. `rpcTimeoutMs` defaults to `30000`.

`queue` is an alias of `procedure`. `procedure` wins when both are set. There is no one-way mode.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/crossbar

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/crossbar/build/CrossbarPlugin/CrossbarPlugin.dll` — config `"name": "CrossbarPlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/crossbar/build/CrossbarPlugin/libCrossbarPlugin.so` or `.dylib` — config `"name": "libCrossbarPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local router

Docker Hub does not publish `crossbario/crossbar:24.10.1`. The sample uses the newest stable tag, `crossbario/crossbar:cpy-slim-amd64-23.1.2`. The protocol port inside the container is `8080`. The compose sample publishes that WebSocket on the host as `18080`, so it can run next to the Kafka sample (Kafka UI already uses host port `8080`).

The compose sample is in [`communication-plugin-samples/crossbar`](../../communication-plugin-samples/crossbar). Its router config is `.crossbar/config.json`: realm `realm1`, WebSocket path `/ws`, anonymous role allowed to `register`, `call`, `publish`, and `subscribe`.

A host-side gateway talking to that sample uses port `18080`. A gateway on the compose network uses `crossbar:8080`.

## Gateway

`pluginConfig.json` for a router that listens on the protocol port:

```json
{
  "name": "CrossbarPlugin",
  "host": "localhost",
  "port": 8080,
  "realm": "realm1",
  "procedure": "graft.invoke",
  "path": "/ws",
  "rpcTimeoutMs": 30000
}
```

The same router started by the sample is reached from the host with `"port": 18080`.

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `18080` match the published WebSocket of [communication-plugin-samples/crossbar](../../communication-plugin-samples/crossbar). The default protocol port, when nothing is mapped, is `8080`.

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "CrossbarPlugin",
        "host": "localhost",
        "port": 18080,
        "realm": "realm1",
        "procedure": "graft.invoke",
        "path": "/ws",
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
| `name` | yes | `CrossbarPlugin` or `libCrossbarPlugin`. |
| `host` | no | Router hostname. Default `localhost`. |
| `port` | no | WebSocket TCP port. Default `8080`. The sample publishes this as host port `18080`. |
| `realm` | no | WAMP realm. Default `realm1`. |
| `procedure` | no | Registered procedure. Default `graft.invoke`. |
| `queue` | no | Alias of `procedure` when `procedure` is omitted. |
| `path` | no | WebSocket path. Default `/ws`. |
| `rpcTimeoutMs` | no | Client wait for `RESULT` or `ERROR`. Default `30000`. |

## Tests

`ctest` covers configuration and a local WebSocket handshake. It does not start Crossbar. Set `CROSSBAR_LIVE=1` with the sample router listening on `127.0.0.1:18080` to run the opt-in echo round-trip.
