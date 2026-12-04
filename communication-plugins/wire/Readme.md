# Wire Plugin

This plugin carries Graftcode Gateway calls over a raw TCP socket. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++ and links `nlohmann/json` plus `ws2_32` on Windows. There is no vcpkg manifest and no TLS.

The release archive contains only the plugin shared library (`WirePlugin.dll`, `libWirePlugin.so`, or `libWirePlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin.

There is no broker. The gateway binds `host:port` (default `127.0.0.1:5560`). The client connects. One connection carries concurrent calls.

Each frame is little-endian: `uint32` payload length, `uint16` correlation-id length, the id bytes, then the payload. The gateway runs `processMessage` and sends a frame with the same id. The client matches that id with `PendingReplies` and waits until `rpcTimeoutMs` elapses (default `30000`). A response whose first byte is `255` is an error. There is no one-way mode.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/wire

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/wire/build/WirePlugin/Release/WirePlugin.dll` — config `"name": "WirePlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/wire/build/WirePlugin/libWirePlugin.so` or `.dylib` — config `"name": "libWirePlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local listener

No broker. The sample binds `5560` and publishes the Gateway on `10318` and Graft Vision on `10418`.

The compose sample is in [`communication-plugin-samples/wire`](../../communication-plugin-samples/wire).

## Gateway

`pluginConfig.json`:

```json
{
  "name": "WirePlugin",
  "host": "127.0.0.1",
  "port": 5560,
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

End-to-end pairs give the .NET callee port `5560` and the Python callee port `5561`. Each gateway process binds its own port.

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `5560` match [communication-plugin-samples/wire](../../communication-plugin-samples/wire).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "WirePlugin",
        "host": "localhost",
        "port": 5560,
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

`AddConfig` accepts a JSON string, a path to a JSON file, or the name of an environment variable holding either. The key under `configurations` must match the name passed to `InitializeRC`. Load one plugin config per process. The plugin itself receives JSON text or a path to a JSON file. When that JSON wraps the plugin under `plugin` or `configurations.*.plugin`, the plugin reads the inner object. An empty `name` becomes `WirePlugin`.

## Configuration reference

| Field | Required | Description |
|-------|----------|-------------|
| `name` | yes | `WirePlugin` or `libWirePlugin`. Omitted means `WirePlugin`. Any other value is rejected. |
| `host` | no | Address the gateway binds and the client connects to. Empty means `localhost`. `CreateTransport` `ipAddress` fills an empty host. |
| `port` | no | TCP port. `CreateTransport` `port` fills a port left 0. The default is `5560`. |
| `rpcTimeoutMs` | no | Client wait for the matching reply. Default `30000`. |
