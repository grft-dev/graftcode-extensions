# <Channel> Plugin

This plugin carries Graftcode Gateway calls over [<Channel>](<channel-url>). It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. Replace this paragraph with how the protocol is implemented, which third-party libraries are linked, and whether a vcpkg manifest exists. Plaintext only unless the user asked for TLS.

The release archive contains only the plugin shared library (`<Stem>.dll`, `lib<Stem>.so`, or `lib<Stem>.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin. Mention an extra shared library only when the loader opens it at runtime.

Request/reply uses one message per call:

1. Both sides connect to `host:port`.
2. The gateway subscribes to `requestDestination` (default `graft.requests`). Competing consumers join group `graft` when the channel has queue groups or consumer groups. A fan-out channel gives each gateway its own request destination.
3. The client subscribes to `replyDestination`. An empty reply destination means a private destination for that call.
4. Each call publishes the graft bytes with a correlation id. Concurrent calls on one connection are matched by `PendingReplies`.
5. The gateway runs `processMessage` and publishes the response to the reply destination. A response whose first byte is `255` is an error.
6. The client waits for the matching reply until `rpcTimeoutMs` elapses (default `30000`).

There is no one-way mode unless this channel was asked to drop replies. A request without a reply destination is ignored in that case.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/<id>

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/<id>/build/<Stem>/<Stem>.dll` — config `"name": "<Stem>"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/<id>/build/<Stem>/lib<Stem>.so` or `.dylib` — config `"name": "lib<Stem>"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

Replace this section with the broker image, the host port, and a `docker run` line. A bind channel has no broker; say that the gateway binds `<bindPort>` instead.

The compose sample is in [`communication-plugin-samples/<id>`](../../communication-plugin-samples/<id>).

## Gateway

`pluginConfig.json`:

```json
{
  "name": "<Stem>",
  "host": "localhost",
  "port": <brokerPort>,
  "requestDestination": "graft.requests",
  "replyDestination": "graft.replies",
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

End-to-end pairs use separate destinations `graft.requests.netcore` and `graft.requests.python`.

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `<brokerPort>` match [communication-plugin-samples/<id>](../../communication-plugin-samples/<id>).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "<Stem>",
        "host": "localhost",
        "port": <brokerPort>,
        "requestDestination": "graft.requests",
        "replyDestination": "graft.replies",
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

`AddConfig` accepts a JSON string, a path to a JSON file, or the name of an environment variable holding either. The key under `configurations` must match the name passed to `InitializeRC`. Load one plugin config per process. The plugin itself receives JSON text or a path to a JSON file.

## Configuration reference

| Field | Required | Description |
|-------|----------|-------------|
| `name` | yes | `<Stem>` or `lib<Stem>`. Omitted means `<Stem>`. Any other value is rejected. |
| `host` | no | Broker host. Empty means `localhost`. `CreateTransport` `ipAddress` fills an empty host. |
| `port` | no | Broker port. `CreateTransport` `port` fills a port left 0. The channel default is `<brokerPort>`. |
| `requestDestination` | no | Request destination. Default `graft.requests`. Rename this field together with the parser, the sample, and `pairs.json`. |
| `replyDestination` | no | Reply destination. Empty means a private destination per call. |
| `rpcTimeoutMs` | no | Client wait for the matching reply. Default `30000`. |
