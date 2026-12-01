# NATS Plugin

This plugin carries Graftcode Gateway calls over [NATS](https://docs.nats.io/). It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. The plaintext NATS protocol (`INFO`, `CONNECT`, `SUB`, `PUB`, `MSG`, `PING`, `PONG`) runs in-process over a TCP socket. There is no libuv, no OpenSSL, and no third-party NATS client. CMake FetchContent builds nlohmann/json `v3.12.0` into the plugin. There is no vcpkg manifest.

The release archive contains only the plugin shared library (`NatsPlugin.dll`, `libNatsPlugin.so`, or `libNatsPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin.

After the server's `INFO`, the plugin sends:

```text
CONNECT {"verbose":false,"pedantic":false,"tls_required":false,"lang":"cpp","version":"1.0.0","protocol":1,"echo":false,"headers":true,"no_responders":true}
```

The local broker is plaintext (`nats://`). TLS URLs are rejected.

Request/reply uses one NATS message per call:

1. Both sides connect to `host:port` (default `localhost:4222`).
2. The gateway subscribes to `subject` (default `graft.requests`). Several gateways on that subject join queue group `graft`, so one of them receives each request. A subscription creates the subject; the broker does not need it declared.
3. The client subscribes once to its private inbox `_INBOX.<instance>.*`.
4. Each call publishes `PUB <subject> <inbox> <len>` followed by the graft bytes. The reply subject is `_INBOX.<instance>.<id>`. Concurrent calls on one connection are matched by `PendingReplies` on that id.
5. The gateway runs `processMessage` and publishes the response to the reply-to inbox.
6. The client waits for the matching `MSG` until `rpcTimeoutMs` elapses (default `30000`).

There is no one-way mode. A request without a reply-to is ignored. `queue` is an alias of `subject`.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/nats

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/nats/build/NatsPlugin/NatsPlugin.dll` — config `"name": "NatsPlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/nats/build/NatsPlugin/libNatsPlugin.so` or `.dylib` — config `"name": "libNatsPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

The broker is the official image `nats:2` (plaintext port `4222`, no authentication).

```bash
docker run -d --name graftcode-nats -p 4222:4222 nats:2
```

The compose sample is in [`communication-plugin-samples/nats`](../../communication-plugin-samples/nats). It starts the broker and three Gateway processes on subject `graft.requests`.

## Gateway

`pluginConfig.json`:

```json
{
  "name": "NatsPlugin",
  "url": "nats://localhost:4222",
  "host": "localhost",
  "port": 4222,
  "subject": "graft.requests",
  "rpcTimeoutMs": 30000
}
```

`queue` may be used instead of `subject`. When both are set, `subject` wins. `host` and `port` override the host and port parsed from `url`.

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

End-to-end pairs use separate subjects `graft.requests.netcore` and `graft.requests.python`.

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `4222` match [communication-plugin-samples/nats](../../communication-plugin-samples/nats).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "NatsPlugin",
        "host": "localhost",
        "port": 4222,
        "subject": "graft.requests",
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
| `name` | yes | `NatsPlugin` or `libNatsPlugin`. Omitted means `NatsPlugin`. |
| `url` | no | Broker URL. Default `nats://localhost:4222`. Plaintext `nats://` only. |
| `host` | no | Broker host. Overrides `url`. Empty means the host from `url`, otherwise `localhost`. `CreateTransport` `ipAddress` fills an empty host. |
| `port` | no | Broker port. Overrides `url`. Default `4222`. `CreateTransport` `port` fills a port left empty. |
| `subject` | no | Request subject. Default `graft.requests`. |
| `queue` | no | Alias of `subject`. `subject` wins when both are set. This is not the NATS queue group. |
| `rpcTimeoutMs` | no | Client wait for the matching reply. Default `30000`. |
