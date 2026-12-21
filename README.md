# graftcode-extensions

Official open-source Graftcode Gateway plugins. Each plugin carries Graft calls over an external channel instead of the Gateway's built-in servers. The Gateway and the calling runtime select a plugin by configuration; they do not share code.

## Pick a plugin

| Plugin | Channel | Modes | Local setup | Docs |
|--------|---------|-------|-------------|------|
| [rabbitmq](communication-plugins/rabbitmq/Readme.md) | RabbitMQ (AMQP 0-9-1) | request/reply and one-way | [communication-plugin-samples/rabbitmq](communication-plugin-samples/rabbitmq) | [Readme](communication-plugins/rabbitmq/Readme.md) |
| [servicebus](communication-plugins/servicebus/Readme.md) | Azure Service Bus (AMQP 1.0) | request/reply and one-way | [communication-plugin-samples/servicebus](communication-plugin-samples/servicebus) | [Readme](communication-plugins/servicebus/Readme.md) |
| [kafka](communication-plugins/kafka/Readme.md) | Apache Kafka; Redpanda uses this plugin (Kafka API, host port 19092) | request/reply | [communication-plugin-samples/kafka](communication-plugin-samples/kafka) | [Readme](communication-plugins/kafka/Readme.md) |
| [sqs](communication-plugins/sqs/Readme.md) | Amazon SQS | request/reply and one-way | [communication-plugin-samples/sqs](communication-plugin-samples/sqs) (LocalStack) | [Readme](communication-plugins/sqs/Readme.md) |
| [pubsub](communication-plugins/pubsub/Readme.md) | Google Cloud Pub/Sub | request/reply and one-way | [communication-plugin-samples/pubsub](communication-plugin-samples/pubsub) (Pub/Sub emulator) | [Readme](communication-plugins/pubsub/Readme.md) |
| [beanstalk](communication-plugins/beanstalk/Readme.md) | beanstalkd | request/reply | [communication-plugin-samples/beanstalk](communication-plugin-samples/beanstalk) | [Readme](communication-plugins/beanstalk/Readme.md) |
| [activemq](communication-plugins/activemq/Readme.md) | ActiveMQ (STOMP 1.2) | request/reply | [communication-plugin-samples/activemq](communication-plugin-samples/activemq) | [Readme](communication-plugins/activemq/Readme.md) |
| [bull](communication-plugins/bull/Readme.md) | Redis lists (Bull names) | request/reply | [communication-plugin-samples/bull](communication-plugin-samples/bull) | [Readme](communication-plugins/bull/Readme.md) |
| [crossbar](communication-plugins/crossbar/Readme.md) | Crossbar.io (WAMP JSON) | request/reply | [communication-plugin-samples/crossbar](communication-plugin-samples/crossbar) | [Readme](communication-plugins/crossbar/Readme.md) |
| [malamute](communication-plugins/malamute/Readme.md) | Malamute (ZeroMQ MLP) | request/reply | [communication-plugin-samples/malamute](communication-plugin-samples/malamute) | [Readme](communication-plugins/malamute/Readme.md) |
| [nats](communication-plugins/nats/Readme.md) | NATS | request/reply | [communication-plugin-samples/nats](communication-plugin-samples/nats) | [Readme](communication-plugins/nats/Readme.md) |
| [nsq](communication-plugins/nsq/Readme.md) | NSQ | request/reply | [communication-plugin-samples/nsq](communication-plugin-samples/nsq) | [Readme](communication-plugins/nsq/Readme.md) |
| [mosquitto](communication-plugins/mosquitto/Readme.md) | Mosquitto (MQTT 5.0) | request/reply | [communication-plugin-samples/mosquitto](communication-plugin-samples/mosquitto) | [Readme](communication-plugins/mosquitto/Readme.md) |
| [pulsar](communication-plugins/pulsar/Readme.md) | Apache Pulsar | request/reply | [communication-plugin-samples/pulsar](communication-plugin-samples/pulsar) | [Readme](communication-plugins/pulsar/Readme.md) |
| [zeromq](communication-plugins/zeromq/Readme.md) | ZeroMQ (ROUTER/DEALER) | request/reply | [communication-plugin-samples/zeromq](communication-plugin-samples/zeromq) | [Readme](communication-plugins/zeromq/Readme.md) |
| [rocketmq](communication-plugins/rocketmq/Readme.md) | Apache RocketMQ 5 (gRPC proxy) | request/reply | [communication-plugin-samples/rocketmq](communication-plugin-samples/rocketmq) | [Readme](communication-plugins/rocketmq/Readme.md) |
| [wire](communication-plugins/wire/Readme.md) | Wire (raw TCP) | request/reply | [communication-plugin-samples/wire](communication-plugin-samples/wire) | [Readme](communication-plugins/wire/Readme.md) |
| [aeron](communication-plugins/aeron/Readme.md) | Aeron (UDP unicast) | request/reply | [communication-plugin-samples/aeron](communication-plugin-samples/aeron) | [Readme](communication-plugins/aeron/Readme.md) |

All local Docker setups, ports, and startup instructions are documented in
[communication-plugin-samples/README.md](communication-plugin-samples/README.md). Each setup starts its middleware and
three Gateway servers consuming from the same request destination. The ZeroMQ sample starts one Gateway and no broker. That process binds the ZeroMQ port. The Wire sample starts one Gateway and no broker. That process binds TCP port `5560`. The Aeron sample starts one Gateway and no broker. That process subscribes to UDP `40123`.

Payment provider plugins for paid MCP tools (x402 in the Gateway core) live under [payment-plugins](payment-plugins/README.md): [zevio](payment-plugins/zevio/Readme.md) (`payment.zevio`). They are not transport plugins and are loaded through the Gateway `--paymentConfig`, not `--config`.

OpenTelemetry / Application Insights lives under [observability/opentelemetry](observability/opentelemetry/dotnet/appinsights/GraftCode.Netcore.Telemetry.AppInsightsConnector/README.md). It is not a transport plugin.

Use RabbitMQ or Kafka when you already run that broker. The Kafka plugin also talks to Redpanda, which exposes the Kafka API; the local compose file publishes it on `localhost:19092`. Use Service Bus or SQS when the deployment is already on Azure or AWS. Use Pub/Sub when the deployment is already on Google Cloud. Use Beanstalk when you already run beanstalkd. SQS and Pub/Sub each need one reply destination per client process; Service Bus can share one session-enabled reply queue. Each Beanstalk client watches its own reply tube. Each Bull client pops its own reply list (`bull:graft.replies.<instance>:wait`). Use Crossbar when you already run a Crossbar.io router. Several gateways can register the same procedure; the plugin asks the router for round-robin invocations. Use NATS when you already run that broker. Several gateways on the same subject join queue group `graft`, so one of them receives each request. Each client subscribes to a private inbox `_INBOX.<instance>.*`. Use NSQ when you already run nsqd. Each client subscribes to its own reply topic (`graft_replies_<instance>`, channel `graft`); gateways share channel `gg` on the request topic. Use Mosquitto when you already run an MQTT broker. Each gateway needs its own request topic, because MQTT delivers a copy of every message to every subscriber. Use Pulsar when you already run that broker. Each client keeps a private subscription on the reply topic and accepts only its `correlation-id`. Several gateways share the subscription `graft-gateway` on the request topic. Use ZeroMQ when the client connects straight to the gateway over TCP. The gateway binds one ROUTER socket (`tcp://*:5555` by default) and each client connects with a DEALER. Each gateway process needs its own port. Use Aeron when the client sends to the gateway over UDP unicast. There is no broker: the gateway subscribes to `127.0.0.1:40123` and each client binds its own reply port. Each process starts its own media driver. Use Wire when the client connects straight to the gateway over a raw TCP socket. The gateway binds `127.0.0.1:5560` by default, and one connection carries concurrent calls matched by a correlation id. Each gateway process needs its own port. Use RocketMQ when you already run a RocketMQ 5 gRPC proxy. The plugin does not speak the 4.x remoting protocol. Gateways share consumer group `graft-gateway` on the request topic, and each client uses its own group `graft-client-<id>` on the reply topic.

## Release archives

Each release archive is flat and contains the plugin shared library. Third-party libraries are linked into that library. A client does not install OpenSSL, curl, zlib, the AWS SDK, the Azure SDK, or the VC++ Redistributable to load these plugins.

- **Windows.** The archive is the plugin DLL only. The MSVC CRT is static (`/MT`). `ucrtbase.dll` and other Windows system libraries stay on the machine.
- **Linux and macOS.** The archive is the plugin `.so` or `.dylib` only. glibc, libstdc++, libc++, and libSystem stay on the host.
- **Linux Kafka.** The archive also contains `libsasl2.so.2` and `libsasl2.so.2.0.25`. Cyrus SASL loads mechanism modules at runtime, so that library stays shared. Copy those files next to `libKafkaPlugin.so`.

`name` in the config is the plugin stem on every operating system: `SqsPlugin` for `SqsPlugin.dll`, `libSqsPlugin.so`, and `libSqsPlugin.dylib`. The loader adds the `lib` prefix and the extension. Do not put `lib` in `name`.

## Use a plugin

1. Download the release archive for the platform, or build the plugin (see its Readme).
2. Put `gg`, the hosted module, and the plugin library in one folder. For Linux Kafka, also put `libsasl2.so.2` and `libsasl2.so.2.0.25` from the same archive there.
3. Start the Gateway with `--config` and one of the JSON files below. Verified local Docker layouts are available under [communication-plugin-samples](communication-plugin-samples/README.md).
4. Call the Gateway from .NET or Java with the Hypertube SDK (see [Client configuration](#client-configuration)), or open `http://localhost:81/GV` and install the generated package.

How the Gateway loads a plugin is described in the "Plugin server config" section of the [Graftcode Gateway](https://github.com/grft-dev/graftcode-gateway) README.

## Gateway config

The Gateway `--config` file is the plugin object. The calling runtime wraps that same object in `configurations` → package name → `plugin`. `name` is the stem on every operating system (`RabbitmqPlugin`). The Linux and macOS files are `libRabbitmqPlugin.so` and `libRabbitmqPlugin.dylib`. Field lists are in each plugin Readme.

RabbitMQ (`communication-plugins/rabbitmq/Readme.md`):

```json
{
  "name": "RabbitmqPlugin",
  "host": "localhost",
  "port": 5672,
  "queue": "myqueue",
  "user": "guest",
  "password": "guest",
  "vhost": "/",
  "rpcTimeoutMs": 30000
}
```

Service Bus (`communication-plugins/servicebus/Readme.md`):

```json
{
  "name": "ServiceBusPlugin",
  "connectionString": "Endpoint=sb://<namespace>.servicebus.windows.net/;SharedAccessKeyName=<keyName>;SharedAccessKey=<key>",
  "queue": "myqueue",
  "replyQueue": "myqueue.reply",
  "rpcTimeoutMs": 30000
}
```

Kafka (`communication-plugins/kafka/Readme.md`):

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

Redpanda uses the same `KafkaPlugin` (`communication-plugins/kafka/Readme.md`). `name` is `KafkaPlugin` on every operating system. Callers set a `groupId` other than `graft-gateway`.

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

SQS (`communication-plugins/sqs/Readme.md`, LocalStack):

```json
{
  "name": "SqsPlugin",
  "region": "us-east-1",
  "endpointOverride": "http://localhost:4566",
  "accessKeyId": "test",
  "secretAccessKey": "test",
  "requestQueueUrl": "http://sqs.us-east-1.localhost.localstack.cloud:4566/000000000000/graft-requests",
  "waitTimeSeconds": 10,
  "visibilityTimeoutSeconds": 60,
  "verifySsl": false
}
```

Pub/Sub (`communication-plugins/pubsub/Readme.md`, emulator):

```json
{
  "name": "PubSubPlugin",
  "projectId": "graftcode-local",
  "emulatorHost": "localhost:8085",
  "requestTopic": "graft-requests",
  "ackDeadlineSeconds": 60,
  "autoCreate": true,
  "verifySsl": false
}
```

Beanstalk (`communication-plugins/beanstalk/Readme.md`):

```json
{
  "name": "BeanstalkPlugin",
  "host": "localhost",
  "port": 11300,
  "tube": "graft.requests",
  "rpcTimeoutMs": 30000
}
```

ActiveMQ (`communication-plugins/activemq/Readme.md`):

```json
{
  "name": "ActivemqPlugin",
  "host": "localhost",
  "port": 61613,
  "queue": "graft.requests",
  "user": "admin",
  "password": "admin",
  "rpcTimeoutMs": 30000
}
```

Bull (`communication-plugins/bull/Readme.md`):

```json
{
  "name": "BullPlugin",
  "host": "localhost",
  "port": 6379,
  "requestQueue": "graft.requests",
  "rpcTimeoutMs": 30000
}
```

Crossbar (`communication-plugins/crossbar/Readme.md`). Port `8080` is the router protocol port. The sample publishes that WebSocket on the host as `18080`:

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

Malamute (`communication-plugins/malamute/Readme.md`):

```json
{
  "name": "MalamutePlugin",
  "host": "localhost",
  "port": 9999,
  "service": "graft",
  "rpcTimeoutMs": 30000
}
```

NATS (`communication-plugins/nats/Readme.md`):

```json
{
  "name": "NatsPlugin",
  "host": "localhost",
  "port": 4222,
  "subject": "graft.requests",
  "rpcTimeoutMs": 30000
}
```

NSQ (`communication-plugins/nsq/Readme.md`):

```json
{
  "name": "NsqPlugin",
  "host": "localhost",
  "port": 4150,
  "requestTopic": "graft_requests",
  "rpcTimeoutMs": 30000
}
```

Mosquitto (`communication-plugins/mosquitto/Readme.md`):

```json
{
  "name": "MosquittoPlugin",
  "host": "localhost",
  "port": 1883,
  "requestTopic": "graft/requests",
  "replyTopic": "graft/replies",
  "rpcTimeoutMs": 30000
}
```

Pulsar (`communication-plugins/pulsar/Readme.md`). The sample publishes the admin port `8080` on the host as `18081`. The plugin uses binary port `6650`:

```json
{
  "name": "PulsarPlugin",
  "serviceUrl": "pulsar://localhost:6650",
  "requestTopic": "persistent://public/default/graft-requests",
  "replyTopic": "persistent://public/default/graft-replies",
  "rpcTimeoutMs": 30000
}
```

ZeroMQ (`communication-plugins/zeromq/Readme.md`). There is no broker. The sample binds `5555` and publishes the Gateway on `10320` and Graft Vision on `10420`:

```json
{
  "name": "ZeromqPlugin",
  "host": "localhost",
  "port": 5555,
  "rpcTimeoutMs": 30000
}
```

Aeron (`communication-plugins/aeron/Readme.md`). There is no broker. The sample subscribes to UDP `40123` and publishes the Gateway on `10315` and Graft Vision on `10415`:

```json
{
  "name": "AeronPlugin",
  "endpoint": "127.0.0.1:40123",
  "requestStream": 1001,
  "replyStream": 1002,
  "rpcTimeoutMs": 30000
}
```

Wire (`communication-plugins/wire/Readme.md`). There is no broker. The sample binds `5560` and publishes the Gateway on `10318` and Graft Vision on `10418`:

```json
{
  "name": "WirePlugin",
  "host": "127.0.0.1",
  "port": 5560,
  "rpcTimeoutMs": 30000
}
```

RocketMQ (`communication-plugins/rocketmq/Readme.md`). `endpoint` is the gRPC proxy, not the NameServer. The sample publishes that proxy on `8081` and the Gateway on `10316` and Graft Vision on `10416`:

```json
{
  "name": "RocketmqPlugin",
  "endpoint": "127.0.0.1:8081",
  "requestTopic": "graft-requests",
  "replyTopic": "graft-replies",
  "rpcTimeoutMs": 30000
}
```

## Client configuration

A .NET client can call the gateway directly through the Hypertube SDK. The client config wraps the plugin object in `configurations` → package name → `plugin`, with no `runtime` or `host` keys; the plugin carries the transport.

```csharp
using Hypertube.Netcore.Sdk;
using Hypertube.Netcore.Sdk.Configuration;

RuntimeBridge.AddConfig(ConfigPriority.User, configJsonOrPathToFile);
var rtmCtx = RuntimeBridge.InitializeRC("graft.nuget.netapp");
var result = rtmCtx.GetType("netapp.Calculator").CreateInstance()
    .InvokeInstanceMethod("Add", 1, 2).Execute().GetValue();
```

`AddConfig` accepts a JSON string, a path to a JSON file, or the name of an environment variable holding either. The key under `configurations` must match the name passed to `InitializeRC`. Load one plugin config per process.

A Java client loads the same plugin object through `com.hypertube.sdk.RuntimeBridge`. Put the directory that contains the plugin library on `PATH` (Windows) or `LD_LIBRARY_PATH` (Linux and macOS). `name` stays the stem. The [RabbitMQ client configuration](communication-plugins/rabbitmq/Readme.md#client-configuration) has a Java example.

| Plugin | Client config | `name` |
|---|---|---|
| RabbitMQ | [rabbitmq/Readme.md](communication-plugins/rabbitmq/Readme.md#client-configuration) | `RabbitmqPlugin` |
| Kafka and Redpanda | [kafka/Readme.md](communication-plugins/kafka/Readme.md#client-configuration) | `KafkaPlugin` |
| Service Bus | [servicebus/Readme.md](communication-plugins/servicebus/Readme.md#client-configuration) | `ServiceBusPlugin` |
| SQS | [sqs/Readme.md](communication-plugins/sqs/Readme.md#client-configuration) | `SqsPlugin` |
| Pub/Sub | [pubsub/Readme.md](communication-plugins/pubsub/Readme.md#client-configuration) | `PubSubPlugin` |
| Beanstalk | [beanstalk/Readme.md](communication-plugins/beanstalk/Readme.md#client-configuration) | `BeanstalkPlugin` |
| ActiveMQ | [activemq/Readme.md](communication-plugins/activemq/Readme.md#client-configuration) | `ActivemqPlugin` |
| Bull | [bull/Readme.md](communication-plugins/bull/Readme.md#client-configuration) | `BullPlugin` |
| Crossbar | [crossbar/Readme.md](communication-plugins/crossbar/Readme.md#client-configuration) | `CrossbarPlugin` |
| Malamute | [malamute/Readme.md](communication-plugins/malamute/Readme.md#client-configuration) | `MalamutePlugin` |
| NATS | [nats/Readme.md](communication-plugins/nats/Readme.md#client-configuration) | `NatsPlugin` |
| NSQ | [nsq/Readme.md](communication-plugins/nsq/Readme.md#client-configuration) | `NsqPlugin` |
| Mosquitto | [mosquitto/Readme.md](communication-plugins/mosquitto/Readme.md#client-configuration) | `MosquittoPlugin` |
| Pulsar | [pulsar/Readme.md](communication-plugins/pulsar/Readme.md#client-configuration) | `PulsarPlugin` |
| ZeroMQ | [zeromq/Readme.md](communication-plugins/zeromq/Readme.md#client-configuration) | `ZeromqPlugin` |
| RocketMQ | [rocketmq/Readme.md](communication-plugins/rocketmq/Readme.md#client-configuration) | `RocketmqPlugin` |

Part of the [Graftcode](https://github.com/grft-dev/graftcode) project.
