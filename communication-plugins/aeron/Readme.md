# Aeron Plugin

This plugin carries Graftcode Gateway calls over Aeron UDP unicast. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent pins [Aeron](https://github.com/real-logic/aeron) tag `1.46.7` and builds the embedded C media driver (`aeron_driver_static`, which includes the C client) plus nlohmann/json `v3.12.0`. There is no vcpkg manifest and no broker process.

Each plugin process starts its own media driver with `aeron_driver_start` and a private `aeron.dir` under the temporary directory. `configure` does not start the driver. `start` starts it for the gateway, and the client starts it on the first `SendCommand`. `stop` (and the client destructor) calls `aeron_driver_close`.

The release archive contains only the plugin shared library (`AeronPlugin.dll`, `libAeronPlugin.so`, or `libAeronPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. The media driver is linked into the plugin.

Request/response uses one UDP channel and a little-endian frame. The server subscribes to `aeron:udp?endpoint=<endpoint>` on `requestStream` (`1001` by default). The client publishes to that channel. The client subscribes to `aeron:udp?endpoint=<replyEndpoint>` on `replyStream` (`1002`). The server publishes the response to the reply endpoint taken from the frame.

Frame layout, little-endian:

- `uint16` length of the reply endpoint
- endpoint bytes (`host:port`)
- `uint16` length of the correlation id
- correlation id bytes
- graft payload

A response uses the same correlation id and an empty endpoint (length 0). Several `SendCommand` calls may run at once; replies are matched with `PendingReplies`. `rpcTimeoutMs` defaults to `30000`. There is no one-way mode.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/aeron

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Git is required. FetchContent clones Aeron tag `1.46.7`.

Output:

- Windows: `communication-plugins/aeron/build/AeronPlugin/Release/AeronPlugin.dll` — config `"name": "AeronPlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/aeron/build/AeronPlugin/libAeronPlugin.so` or `.dylib` — config `"name": "libAeronPlugin"`.

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local listener

No broker. Each process starts its own media driver. The sample subscribes to UDP `40123` and publishes the Gateway on `10315` and Graft Vision on `10415`. A second gateway needs its own endpoint.

The compose sample is in [`communication-plugin-samples/aeron`](../../communication-plugin-samples/aeron).

`ctest` skips the live echo unless `AERON_LIVE=1`. The smoke test checks that `configure` without `start` does not call `aeron_driver_start`.

## Gateway

`pluginConfig.json`:

```json
{
  "name": "AeronPlugin",
  "endpoint": "localhost:40123",
  "requestStream": 1001,
  "replyStream": 1002,
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\PhysicsCalculator.dll --config .\pluginConfig.json
```

The gateway does not set `replyEndpoint`. Each client puts its own reply endpoint in the frame. Two gateway processes cannot bind the same UDP endpoint.

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. `endpoint` is the gateway address. `replyEndpoint` is the UDP address this process subscribes to.

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "AeronPlugin",
        "endpoint": "localhost:40123",
        "replyEndpoint": "localhost:40124",
        "requestStream": 1001,
        "replyStream": 1002,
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

`AddConfig` accepts a JSON string, a path to a JSON file, or the name of an environment variable holding either. The key under `configurations` must match the name passed to `InitializeRC`. Load one plugin config per process. Each process has its own media driver and its own `aeron.dir`. When the JSON wraps the plugin under `plugin` or `configurations.*.plugin`, the plugin reads the inner object. An empty `name` becomes `AeronPlugin`.

## Configuration reference

| Field | Required | Description |
|-------|----------|-------------|
| `name` | yes | `AeronPlugin` or `libAeronPlugin`. Omitted means `AeronPlugin`. Any other value is rejected. |
| `endpoint` | no | UDP address the client sends to and the server binds. Default `localhost:40123`. |
| `replyEndpoint` | client | UDP address the client binds for replies. Default `localhost:40124`. The server reads the reply address from the frame. |
| `requestStream` | no | Aeron stream for requests. Default `1001`. |
| `replyStream` | no | Aeron stream for replies. Default `1002`. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |

## Znane luki

Lokalny Windows Release z `/MT` zlinkował `aeron_driver_static` (Aeron `1.46.7`) w `AeronPlugin.dll`. Kompilator to MSVC 14.51 (`C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Tools\MSVC\14.51.36231`). Wcześniejsza notatka, że na tej maszynie nie ma `cmake` ani `cl.exe`, jest nieaktualna.

Żywe echo przez media driver zostaje za `AERON_LIVE=1` i nie wchodzi do CI.
