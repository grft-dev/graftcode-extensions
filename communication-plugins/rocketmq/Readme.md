# RocketMQ Plugin

This plugin carries Graftcode Gateway calls over Apache RocketMQ 5.x. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent checks out [apache/rocketmq-clients](https://github.com/apache/rocketmq-clients) tag `cpp-5.1.1` (C++ gRPC client, not the 4.x remoting protocol) and compiles that client as a static library into the plugin, together with nlohmann/json `v3.12.0`. gRPC, protobuf, abseil, and OpenSSL come from vcpkg. On Windows the triplet is `x64-windows-static` so those libraries use `/MT`. The plugin speaks to the RocketMQ 5 proxy gRPC endpoint. `endpoint` is that proxy address, not the NameServer.

`configure` stores the JSON and the `processMessage` callback. It does not construct a producer or a simple consumer, so it does not open a gRPC channel. `start` does. `SendCommand` returns the response bytes.

Request/reply uses message user properties:

- The client publishes to the request topic with `correlation-id` and `reply-to` (the configured reply topic).
- The gateway consumes with a simple consumer (not pop, not orderly) in group `graft-gateway`, calls `processMessage`, and publishes the response to `reply-to` with the same `correlation-id`.
- Each client process uses its own consumer group (`graft-client-<uuid>`) on the reply topic and keeps the reply whose `correlation-id` matches. `rpcTimeoutMs` defaults to `30000`.

The release archive contains the plugin shared library (`RocketmqPlugin.dll`, `libRocketmqPlugin.so`, or `libRocketmqPlugin.dylib`). The RocketMQ client, gRPC, protobuf, abseil, and OpenSSL are linked into that library. On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required.

## Build

Windows needs a bootstrapped vcpkg. `communication-plugins/rocketmq/vcpkg.json` lists `grpc` with the `codegen` feature. The first configure builds static gRPC and needs network access.

```powershell
cmake -G "Visual Studio 18 2026" -A x64 -S . -B build `
  -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake `
  -DVCPKG_OVERLAY_TRIPLETS=<this-dir>/cmake `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static-release `
  -DVCPKG_HOST_TRIPLET=x64-windows-static-release `
  -DVCPKG_INSTALL_OPTIONS=--clean-after-build
cmake --build build --config Release
```

Linux and macOS use the same `find_package` dependencies (protobuf, gRPC 1.46 or newer, abseil, OpenSSL). Ubuntu 22.04's distro gRPC is older than `cpp-5.1.1` needs, so configure passes the vcpkg toolchain there too (the default triplet, not `/MT`). This tree's Windows Release is the configuration that was exercised.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/rocketmq/build/RocketmqPlugin/Release/RocketmqPlugin.dll` — config `"name": "RocketmqPlugin"`. The client and the VC++ runtime are linked in (`/MT`).
- Linux/macOS: `communication-plugins/rocketmq/build/RocketmqPlugin/libRocketmqPlugin.so` or `.dylib` — config `"name": "RocketmqPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

`ctest -C Release` runs the smoke tests. The proxy round-trip is skipped unless `ROCKETMQ_LIVE=1` and a proxy is listening on `127.0.0.1:8081`.

## Local proxy

`communication-plugin-samples/rocketmq` starts NameServer, Broker, and Proxy from `apache/rocketmq:5.3.2`. The gRPC proxy is published on the host as `127.0.0.1:8081`. Remoting port `8080` is not published. Broker listen ports stay on the compose network.

`rocketmq-init` creates `graft-requests` and `graft-replies` with `mqadmin updateTopic`. The broker config also sets `autoCreateTopicEnable=true`, so a first publish can create a topic if init has not run. Which of those two paths the 5.3.2 proxy accepts was not executed in this change (end-to-end was not run).

```powershell
cd communication-plugin-samples/rocketmq
.\run.ps1
```

## Gateway

`pluginConfig.json` for a gateway on the compose network (`proxy` is the service name):

```json
{
  "name": "RocketmqPlugin",
  "endpoint": "proxy:8081",
  "requestTopic": "graft-requests",
  "replyTopic": "graft-replies",
  "rpcTimeoutMs": 30000
}
```

A gateway on the host uses `"endpoint": "127.0.0.1:8081"`.

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport.

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "RocketmqPlugin",
        "endpoint": "127.0.0.1:8081",
        "requestTopic": "graft-requests",
        "replyTopic": "graft-replies",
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

Separate request and reply topics per caller (`graft-requests-netcore` / `graft-replies-netcore` and `graft-requests-python` / `graft-replies-python`) keep several gateways from sharing one subscription. The sample runs three gateways on the single topic `graft-requests` in group `graft-gateway`, so those three compete for messages.

## Configuration reference

| Field | Required | Description |
|-------|----------|-------------|
| `name` | yes | Plugin stem `RocketmqPlugin` on every operating system. The loader opens `RocketmqPlugin.dll`, `libRocketmqPlugin.so`, or `libRocketmqPlugin.dylib`. |
| `endpoint` | no | Proxy gRPC address. Default `127.0.0.1:8081`. Not the NameServer. |
| `requestTopic` / `queue` | no | Request topic. Default `graft-requests`. |
| `replyTopic` / `replyQueue` | no | Reply topic, sent as `reply-to`. Default `graft-replies`. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |
| `tls` | no | TLS to the proxy. Default `false` (plaintext gRPC on the local proxy). |

## Znane luki

Windows Release x64 linked `RocketmqPlugin.dll` with `/MT` against vcpkg gRPC 1.84.0, protobuf 36.2, and OpenSSL 3.6.5. The triplet `x64-windows-static-release` is static and release-only, and it is both the target and the host triplet, so gRPC is built once. `dumpbin /dependents` shows system DLLs only (no `grpc` DLL and no `VCRUNTIME140.dll`). `ctest -C Release` passed 4 tests and skipped `RocketmqLive.EchoOneSendCommand` because `ROCKETMQ_LIVE` was not set.

`cmake/patch-rocketmq-src.cmake` adapts client tag `cpp-5.1.1` to that toolchain: it drops the protobuf 3.19 and OpenSSL 1.1 pins, defines the unprefixed thread-annotation macros MSVC no longer gets from Abseil, switches `JsonStringToMessage` to `absl::Status`, includes `absl/base/thread_annotations.h`, and copies the `protos` submodule files that Windows git stores as symlink text.

End-to-end pairs were not run. Topic creation (`mqadmin updateTopic` in `rocketmq-init`, and `autoCreateTopicEnable` on the broker) was not executed against a live proxy, so it is not known which of the two the 5.3.2 proxy required. There is no ACL in the sample. The client does not speak RocketMQ 4.x remoting. Linux and macOS were not built locally.
