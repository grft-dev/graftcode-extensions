# Malamute Plugin

This plugin carries Graftcode Gateway calls over [Malamute](https://github.com/zeromq/malamute), the ZeroMQ enterprise messaging broker. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds [libzmq](https://github.com/zeromq/libzmq) `v4.3.5` statically (no TLS, no libsodium, no CURVE, no tests) and the [cppzmq](https://github.com/zeromq/cppzmq) `v4.10.0` headers, plus nlohmann/json `v3.12.0`, into the plugin. There is no vcpkg manifest. The socket is `ZMQ_DEALER` with the NULL security mechanism.

The release archive contains only the plugin shared library (`MalamutePlugin.dll`, `libMalamutePlugin.so`, or `libMalamutePlugin.dylib`). libzmq is linked into that library. On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install ZeroMQ, libsodium, or another runtime for this plugin.

Request/reply uses the Malamute protocol (MLP), version 1:

1. Both sides send `CONNECTION-OPEN` with their own client address. The on-wire signature is `0xAAA8` (`0xAAA0 | 8` in `mlm_proto.c` of zeromq/malamute). `CONNECTION-OPEN` also carries the protocol string `MALAMUTE` and version `1`.
2. The gateway sends `SERVICE-OFFER` for `service` (default `graft`). A client offers a service named with its own connection address so a reply can be routed back to it.
3. The client sends `SERVICE-SEND`. The tracker is the correlation id and the body is the graft bytes.
4. The broker delivers `SERVICE-DELIVER`. The gateway runs `processMessage` and sends `SERVICE-SEND` to the `sender` from that delivery, with the same tracker.
5. The client matches the tracker through `PendingReplies`. `rpcTimeoutMs` defaults to `30000`.

The plugin answers `CONNECTION-PING` with `CONNECTION-PONG` and sends a ping every few seconds so the broker's client timeout does not drop the socket. It also sends `CREDIT` after connect. The malamute broker currently ignores credit. It does not send `CONFIRM`: that command is unimplemented in the broker and disconnects the client. There is no one-way mode.

`CreateTransport` does not open a socket. The dealer connects on the first `SendCommand`. `configure` does not open a socket; `start` does.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/malamute

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/malamute/build/MalamutePlugin/MalamutePlugin.dll` — config `"name": "MalamutePlugin"`. libzmq and the VC++ runtime are linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/malamute/build/MalamutePlugin/libMalamutePlugin.so` or `.dylib` — config `"name": "libMalamutePlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

There is no small official image. [communication-plugin-samples/malamute](../../communication-plugin-samples/malamute) builds `zeromq/malamute` and listens on `tcp://*:9999` with the NULL mechanism. The Linux default without that config file is an IPC endpoint, so the sample config sets the TCP bind explicitly.

```powershell
cd communication-plugin-samples/malamute
.\run.ps1
```

## Gateway

`pluginConfig.json`:

```json
{
  "name": "MalamutePlugin",
  "host": "localhost",
  "port": 9999,
  "service": "graft",
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

Several gateway processes can offer the same service. The broker rotates workers. End-to-end pairs use a distinct service per process, `graft.netcore` and `graft.python`.

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `9999` match [communication-plugin-samples/malamute](../../communication-plugin-samples/malamute).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "MalamutePlugin",
        "host": "localhost",
        "port": 9999,
        "service": "graft",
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
| `name` | yes | `MalamutePlugin` or `libMalamutePlugin`. |
| `host` | no | Broker hostname. Default `localhost`. |
| `port` | no | Broker port. Default `9999`. |
| `service` | no | Service the gateway offers and the client calls. Default `graft`. `queue` is an alias; `service` wins when both are set. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |

## Tests

Smoke tests do not need a broker. `CreateTransport` does not connect until `SendCommand`, and `configure` does not connect until `start`. A live echo runs only when `MALAMUTE_LIVE=1` and malamute is already listening on `127.0.0.1:9999`. The CI workflow does not start a broker and does not set `MALAMUTE_LIVE`.
