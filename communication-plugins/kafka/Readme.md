# Kafka Plugin

This plugin carries Graftcode Gateway calls over Apache Kafka. It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds nlohmann/json `v3.12.0`, librdkafka `v2.8.0` (static `rdkafka++`), zlib `v1.3.1`, and zstd `v1.5.6`, all linked into the plugin. OpenSSL is static too: on Windows configure with the vcpkg toolchain so it is the `/MT` build from `communication-plugins/kafka/vcpkg.json` (the OpenSSL in `Program Files` is `/MD`); on Linux and macOS the build uses the PIC static archive from the system or Homebrew. LZ4 and Snappy are the copies compiled into librdkafka. The first configure needs network access.

Windows and macOS release archives contain only `KafkaPlugin.dll` or `libKafkaPlugin.dylib`. The Linux archive contains `libKafkaPlugin.so` plus `libsasl2.so.2` and `libsasl2.so.2.0.25`. Cyrus SASL loads mechanism modules at runtime, so `libsasl2` stays shared; copy those two files next to the plugin. The plugin's own TLS uses the static OpenSSL. On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install OpenSSL, zlib, zstd, or librdkafka separately.

Kafka has no native request/reply. The plugin uses headers:

1. The client produces to `requestTopic` with `correlation-id` and `reply-to`.
2. The gateway consumes `requestTopic`, runs `processMessage`, and produces the response to `reply-to` (or the configured `replyTopic` when the header is absent), echoing `correlation-id`.
3. The client consumes its reply topic until that correlation id arrives, or `rpcTimeoutMs` elapses.

Each client appends its own instance id to `groupId`, so several clients can share one reply topic. Each consumer group receives the replies and keeps only its correlation id. The gateway uses `groupId` as given (default `graft-gateway`). There is no one-way mode.

`brokers` defaults to `localhost:9092`, `requestTopic` to `graft.requests`, `replyTopic` to `graft.replies`, and `rpcTimeoutMs` to `30000`. `queue` is an alias of `requestTopic`, `replyQueue` of `replyTopic`, and `host` of `brokers`.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/kafka

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
# Windows: add -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/kafka/build/KafkaPlugin/KafkaPlugin.dll` — config `"name": "KafkaPlugin"`
- Linux/macOS: `communication-plugins/kafka/build/KafkaPlugin/libKafkaPlugin.so` or `.dylib` — config `"name": "KafkaPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

Compose files are in [`communication-plugin-samples/kafka`](../../communication-plugin-samples/kafka) (see [communication-plugin-samples/README.md](../../communication-plugin-samples/README.md)), not in this directory.

Apache Kafka (KRaft), broker `localhost:9092`, UI `http://localhost:8080`:

```bash
cd ../../communication-plugin-samples/kafka
docker compose up -d
./scripts/create-topics.sh
```

Redpanda speaks the Kafka API, so this plugin is the Redpanda transport. There is no separate library. From the host, including e2e, set `"brokers": "localhost:19092"`. A container on the Redpanda compose network uses `redpanda:9092`. The compose file does not publish host ports `9092` or `8080`.

```bash
docker compose -f docker-compose.redpanda.yml up -d
```

`redpanda-init` creates `graft.requests`, `graft.replies`, and the e2e topics `graft.requests.netcore`, `graft.replies.netcore`, `graft.requests.python`, and `graft.replies.python`.

.NET callee against Redpanda. `name` is `KafkaPlugin` on every operating system. Callers use a `groupId` other than `graft-gateway`. Python callee topics use the `.python` suffix.

```json
{
  "name": "KafkaPlugin",
  "brokers": "localhost:19092",
  "requestTopic": "graft.requests.netcore",
  "replyTopic": "graft.replies.netcore",
  "groupId": "graft-gateway",
  "rpcTimeoutMs": 30000
}
```

`Run-PluginPairs.ps1 -Plugin redpanda` was not run. Redpanda has no second `ctest`; `KAFKA_LIVE` still covers librdkafka and was not set for this work. The release job stays `kafka`. Linux, macOS, and Windows binaries were not rebuilt here.

## E2E topics

`Run-PluginPairs.ps1 -Plugin kafka` uses the broker-only compose file `communication-plugin-samples/e2e/kafka/docker-compose.yml` (`apache/kafka:3.8.1` on `localhost:9092`). The sample compose stays on the shared topics `graft.requests` and `graft.replies`. The harness creates four topics so the two `gg` processes do not share a request topic:

- .NET callee: `graft.requests.netcore` / `graft.replies.netcore`, gateway `groupId` `graft-gateway`
- Python callee: `graft.requests.python` / `graft.replies.python`, gateway `groupId` `graft-gateway`

`Run-PluginPairs.ps1 -Plugin redpanda` loads the local `KafkaPlugin` (or `libKafkaPlugin`) and starts `communication-plugin-samples/e2e/redpanda/docker-compose.yml`, which includes `communication-plugin-samples/kafka/docker-compose.redpanda.yml`. The broker on the host is `localhost:19092`. The four callee topics above are the same, and `redpanda-init` also creates `graft.requests` and `graft.replies`. Pairs are .NET to .NET, Java to .NET, and Node to Python. Caller group ids are `graft-client-dotnet`, `graft-client-java`, and `graft-client-node`.

Callers use the same `requestTopic` as their callee and their own `groupId`: `graft-client-dotnet`, `graft-client-java`, `graft-client-node`.

## Gateway

`pluginConfig.json`:

```json
{
  "name": "KafkaPlugin",
  "brokers": "localhost:9092",
  "requestTopic": "graft.requests",
  "replyTopic": "graft.replies",
  "groupId": "graft-gateway",
  "rpcTimeoutMs": 30000
}
```

```powershell
./gg .\PhysicsCalculator.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Use a `groupId` different from the gateway's (`graft-gateway`).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "KafkaPlugin",
        "brokers": "localhost:9092",
        "requestTopic": "graft.requests",
        "replyTopic": "graft.replies",
        "groupId": "graft-client",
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
| `name` | yes | Plugin library name without extension. |
| `brokers` / `host` | no | Bootstrap servers. Default `localhost:9092`. |
| `requestTopic` / `queue` | no | Request topic. Default `graft.requests`. |
| `replyTopic` / `replyQueue` | no | Reply topic. Default `graft.replies`. |
| `groupId` | no | Gateway consumer group, or the prefix of each client's unique group. |
| `rpcTimeoutMs` | no | Client wait for a matching reply. Default `30000`. |
| `securityProtocol` | no | librdkafka `security.protocol`, for example `SASL_SSL` or `SSL`. |
| `saslMechanism` | no | For example `PLAIN` or `SCRAM-SHA-512`. |
| `saslUsername`, `saslPassword` | no | SASL credentials. |
| `sslCaLocation` | no | CA bundle path for TLS. |

Empty security fields leave librdkafka defaults (plaintext for the local compose files).
