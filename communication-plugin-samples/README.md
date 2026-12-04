# Local Docker samples

These samples run each messaging service locally together with three Graftcode
Gateway (`gg`) servers consuming from the same request queue or topic.

Available samples:

- `servicebus` - Azure Service Bus emulator on port `5672`; GG on `10301`
- `rabbitmq` - RabbitMQ on port `5673`, management UI on `15672`; GG on `10302`
- `kafka` - Kafka on port `9092`, Kafka UI on `8080`; GG on `10303`. Redpanda is this same plugin: from this directory, `docker compose -f docker-compose.redpanda.yml up -d` publishes the Kafka API on host port `19092` (containers on the compose network use `redpanda:9092`). That file does not publish `9092` or `8080` and does not start GG.
- `sqs` - LocalStack SQS on port `4566`; GG on `10304`
- `pubsub` - Google Pub/Sub emulator on port `8085`; GG on `10305`
- `beanstalk` - beanstalkd on port `11300`; GG on `10310`, Graft Vision on `10410`
- `activemq` - ActiveMQ Artemis STOMP on port `61613`; GG on `10309`, Graft Vision on `10409`
- `bull` - Redis 7 on port `6379`; GG on `10311`, Graft Vision on `10411`
- `crossbar` - Crossbar.io WebSocket on host port `18080` (container `8080`); GG on `10313`, Graft Vision on `10413`
- `malamute` - Malamute broker built from zeromq/malamute on port `9999`; GG on `10317`, Graft Vision on `10417`
- `nats` - NATS on port `4222`; GG on `10306`, Graft Vision on `10406`
- `nsq` - nsqd TCP on port `4150`, HTTP on `4151`; GG on `10312`, Graft Vision on `10412`
- `mosquitto` - Eclipse Mosquitto 2 on port `1883`; GG on `10308`, Graft Vision on `10408`
- `pulsar` - Apache Pulsar 3.3.0 standalone on binary port `6650`, admin on host `18081`; GG on `10314`, Graft Vision on `10414`
- `zeromq` - no broker; one GG binds ZeroMQ `5555` (published on the host); GG on `10320`, Graft Vision on `10420`
- `wire` - no broker; one GG binds TCP `5560` (published on the host); GG on `10318`, Graft Vision on `10418`
- `aeron` - no broker; one GG subscribes to UDP `40123`; GG on `10315`, Graft Vision on `10415`
- `rocketmq` - Apache RocketMQ 5.3.2 NameServer, broker, and gRPC proxy; proxy on host `8081`; GG on `10316`, Graft Vision on `10416`

The corresponding Graft Vision ports are `10401` through `10405`.

## Prerequisites

- Docker Desktop with Docker Compose
- Internet access during the first image build

The server image downloads the latest Linux Graftcode Gateway and the latest
matching plugin release. Each sample includes `server/netapp.dll` as the hosted
test module.

## Run a sample

Open PowerShell in a sample directory and run:

```powershell
.\run.ps1
```

This executes:

```powershell
docker compose up -d --build
```

Only the first GG server publishes its WebSocket and Vision ports to the host.
The other two servers are internal consumers, avoiding host-port conflicts
while demonstrating competing consumers.

Stop a sample with:

```powershell
docker compose down
```

Use `docker compose down -v` for SQS if you also want to remove persisted
LocalStack data.

## Configuration

The gateway-side plugin configuration is in `server/pluginconfig.json`.
Client applications must use the matching broker address, request destination,
reply destination, and credentials.

`kafka-init`, `redpanda-init`, and `sqs-init` are one-shot initialization services. Their expected
state after startup is `Exited (0)`: Kafka or Redpanda topics, or SQS queues, have been
created successfully. `redpanda-init` creates `graft.requests`, `graft.replies`, and the e2e topics
`graft.requests.netcore`, `graft.replies.netcore`, `graft.requests.python`, and `graft.replies.python`.
`Run-PluginPairs.ps1 -Plugin redpanda` was not run.
