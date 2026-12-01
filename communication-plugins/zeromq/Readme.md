# ZeroMQ Plugin

This plugin carries Graftcode Gateway calls over [ZeroMQ](https://zeromq.org/) (ØMQ) with no broker. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds [libzmq](https://github.com/zeromq/libzmq) `v4.3.5` statically (no TLS, no libsodium, no CURVE, no tests) and the [cppzmq](https://github.com/zeromq/cppzmq) `v4.10.0` headers, plus nlohmann/json `v3.12.0`, into the plugin. There is no vcpkg manifest. The gateway socket is `ZMQ_ROUTER`. The client socket is `ZMQ_DEALER`. The security mechanism is NULL.

The release archive contains only the plugin shared library (`ZeromqPlugin.dll`, `libZeromqPlugin.so`, or `libZeromqPlugin.dylib`). libzmq is linked into that library. On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install ZeroMQ, libzmq.dll, libsodium, or another runtime for this plugin.

Request/reply uses one multipart message. There is no one-way mode.

1. The client connects a `ZMQ_DEALER` to `tcp://host:port` and sends `[correlation-id][payload]`.
2. The gateway binds a `ZMQ_ROUTER` on `tcp://*:port` and receives `[identity][correlation-id][payload]`.
3. The gateway runs `processMessage` and sends `[identity][correlation-id][response]`.
4. The client keeps the correlation id in `PendingReplies` and ignores any other reply on that socket. `rpcTimeoutMs` defaults to `30000`.

`CreateTransport` does not open a socket. The dealer connects on the first `SendCommand`. `configure` does not bind; `start` does. Several `TransportSendCommand` calls may share one dealer. The correlation id separates their replies. Two gateways cannot bind the same port, so each callee needs its own port.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/zeromq

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/zeromq/build/ZeromqPlugin/ZeromqPlugin.dll` — config `"name": "ZeromqPlugin"`. libzmq and the VC++ runtime are linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/zeromq/build/ZeromqPlugin/libZeromqPlugin.so` or `.dylib` — config `"name": "libZeromqPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local endpoint

There is no broker. [communication-plugin-samples/zeromq](../../communication-plugin-samples/zeromq) starts one Gateway that binds `tcp://*:5555`. The sample publishes that port on the host as `5555`, Graft Gateway on `10320`, and Graft Vision on `10420`.

```powershell
cd communication-plugin-samples/zeromq
.\run.ps1
```

## Gateway

`pluginConfig.json`:

```json
{
  "name": "ZeromqPlugin",
  "host": "localhost",
  "port": 5555,
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

The server binds `tcp://*:5555` and does not connect to `host`. `host` is the address a client uses. Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

A second gateway process needs another port. End-to-end pairs bind `5555` for .NET and `5556` for Python.

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `5555` match [communication-plugin-samples/zeromq](../../communication-plugin-samples/zeromq).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "ZeromqPlugin",
        "host": "localhost",
        "port": 5555,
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

An empty `port` in that JSON keeps the port passed to `CreateTransport`. When both are empty the port is `5555`.

## Configuration reference

| Field | Required | Description |
|-------|----------|-------------|
| `name` | yes | `ZeromqPlugin` or `libZeromqPlugin`. |
| `host` | no | Address the client connects to. Default `localhost`. The server binds `*` and does not use this field as a bind address. |
| `port` | no | TCP port. Default `5555`. The server binds `tcp://*:port`. The client connects to `tcp://host:port`. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |

## Tests

Smoke tests do not bind. `configure` does not open a socket until `start`, and `CreateTransport` does not connect until `SendCommand`. A live echo runs only when `ZEROMQ_LIVE=1`. That test starts `CreateServer` on `127.0.0.1` and a free port, echoes one payload, and issues one `SendCommand`. The CI workflow does not set `ZEROMQ_LIVE`.

## Znane luki

- Nie ma brokera i nie ma trybu one-way. Jeden proces gatewaya binduje jeden port. Drugi `gg` na tym samym porcie nie wstanie, więc każdy callee ma własny port (`5555` dla .NET, `5556` dla Pythona).
- Brak TLS, CURVE i libsodium. Mechanizm to NULL. Obsługiwany jest tylko `tcp://`. IPC i inproc nie są zaimplementowane.
- Serwer zawsze binduje `tcp://*:port`. Nie da się ograniczyć interfejsu polem `host`.
- Gniazdo ROUTER obsługuje żądania po kolei, na jednym wątku.
- Pełne pary e2e (`.NET` → `.NET`, Java → `.NET`, Node → Python) nie były odpalone. Test live jest pomijany, dopóki proces nie ma `ZEROMQ_LIVE=1`.
