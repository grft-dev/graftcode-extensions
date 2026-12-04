# Pulsar Plugin

This plugin carries Graftcode Gateway calls over Apache Pulsar. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent checks out [pulsar-client-cpp](https://github.com/apache/pulsar-client-cpp) `v3.6.0` and compiles it as a static library into the plugin, together with nlohmann/json `v3.12.0` and standalone Asio `asio-1-31-0`. Protobuf, curl, OpenSSL, zlib, zstd, snappy, and Boost are linked into the same library. On Windows those come from the vcpkg triplet `x64-windows-static` (or `arm64-windows-static`), because the OpenSSL build must use `/MT`. On Linux and macOS, zlib, zstd, and snappy are FetchContent static libraries; OpenSSL, curl, protobuf, and Boost come from the system or Homebrew. The first configure needs network access.

The Windows release archive contains only `PulsarPlugin.dll`. A local Release build of that DLL imports `WS2_32.dll`, `CRYPT32.dll`, `ADVAPI32.dll`, `USER32.dll`, `IPHLPAPI.DLL`, `KERNEL32.dll`, and `dbghelp.dll`, which are Windows system libraries. OpenSSL, curl, protobuf, zlib, zstd, snappy, Boost, and the Pulsar client are linked in. The MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. The Pulsar client does not load an extra shared library at runtime the way Kafka loads `libsasl2`.

Pulsar has no native request/reply. The plugin uses message properties:

1. The client produces to `requestTopic` with `correlation-id` and `reply-to`.
2. The gateway consumes `requestTopic` on the shared subscription `graft-gateway`, runs `processMessage`, and produces the response to `reply-to` (or the configured `replyTopic` when the property is absent), echoing `correlation-id`.
3. The client consumes its reply topic until that correlation id arrives, or `rpcTimeoutMs` elapses.

Each client creates an exclusive subscription `graft-client-<instance>` on the reply topic, so several clients can share one reply topic and keep only their own correlation id. Several gateways share `graft-gateway` and compete for requests. There is no one-way mode.

`serviceUrl` defaults to `pulsar://localhost:6650`, `requestTopic` to `persistent://public/default/graft-requests`, `replyTopic` to `persistent://public/default/graft-replies`, and `rpcTimeoutMs` to `30000`. `host` is an alias of `serviceUrl` (a bare host becomes `pulsar://<host>:6650`), `queue` of `requestTopic`, and `replyQueue` of `replyTopic`. `name` must be `PulsarPlugin` or `libPulsarPlugin`.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/pulsar

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
# Windows: the vcpkg toolchain and the static triplet. CMake loads the toolchain
# before this project can set the triplet, so pass it on the command line.
# cmake -S . -B build -G "Visual Studio 18 2026" -A x64 ^
#   -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake ^
#   -DVCPKG_TARGET_TRIPLET=x64-windows-static
cmake --build build --config Release
```

Windows needs a bootstrapped vcpkg. `communication-plugins/pulsar/vcpkg.json` lists the static ports. Linux needs `build-essential`, `cmake`, `git`, `patchelf`, `pkg-config`, `libssl-dev`, `libcurl4-openssl-dev`, `libprotobuf-dev`, `protobuf-compiler`, `libboost-regex-dev`, `libboost-serialization-dev`, and `libboost-date-time-dev`. macOS needs Homebrew `cmake`, `openssl`, `protobuf`, `boost`, and `curl`.

Output:

- Windows: `communication-plugins/pulsar/build/PulsarPlugin/Release/PulsarPlugin.dll` — config `"name": "PulsarPlugin"`
- Linux/macOS: `communication-plugins/pulsar/build/PulsarPlugin/libPulsarPlugin.so` or `.dylib` — config `"name": "libPulsarPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

Smoke tests do not need a broker. `PulsarTransport.LiveEcho` runs only when `PULSAR_LIVE=1` and a broker is listening on `pulsar://127.0.0.1:6650`.

```bash
ctest --test-dir build -C Release --output-on-failure
```

## Local broker

Compose files are in [`communication-plugin-samples/pulsar`](../../communication-plugin-samples/pulsar).

Apache Pulsar `3.3.0` standalone, binary protocol `localhost:6650`. The image admin port `8080` is published on the host as `18081` because Kafka UI already uses `8080`. The plugin uses only `6650`.

```bash
cd ../../communication-plugin-samples/pulsar
docker compose up -d
```

`run.ps1` runs that compose command. Three `gg` processes consume `persistent://public/default/graft-requests`. The first publishes `10314` and `10414`.

## E2E topics

`Run-PluginPairs.ps1 -Plugin pulsar` uses `communication-plugin-samples/e2e/pulsar/docker-compose.yml` (`apachepulsar/pulsar:3.3.0` on `localhost:6650`). The sample compose stays on `persistent://public/default/graft-requests` and `persistent://public/default/graft-replies`. The harness uses four topics so the two `gg` processes do not share a request topic:

- .NET callee: `persistent://public/default/graft-requests-netcore` / `persistent://public/default/graft-replies-netcore`
- Python callee: `persistent://public/default/graft-requests-python` / `persistent://public/default/graft-replies-python`

## Gateway

`pluginConfig.json`:

```json
{
  "name": "PulsarPlugin",
  "serviceUrl": "pulsar://localhost:6650",
  "requestTopic": "persistent://public/default/graft-requests",
  "replyTopic": "persistent://public/default/graft-replies",
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\PhysicsCalculator.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport.

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "PulsarPlugin",
        "serviceUrl": "pulsar://localhost:6650",
        "requestTopic": "persistent://public/default/graft-requests",
        "replyTopic": "persistent://public/default/graft-replies",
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
| `name` | yes | `PulsarPlugin` or `libPulsarPlugin`. |
| `serviceUrl` / `host` | no | Pulsar service URL. Default `pulsar://localhost:6650`. |
| `requestTopic` / `queue` | no | Request topic. Default `persistent://public/default/graft-requests`. |
| `replyTopic` / `replyQueue` | no | Reply topic. Default `persistent://public/default/graft-replies`. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |
