# Communication plugin reference

Use this with the templates linked from [SKILL.md](SKILL.md). Do not open another plugin to learn the layout, the ABI, or the CMake. Paths below are relative to `graftcode-extensions/`.

## Tokens

- `<id>` lowercase directory, `<Name>` PascalCase, `<Stem>` is `<Name>Plugin`.
- `<NAME>` is `<Name>` in uppercase. It appears only as the `<NAME>_PLUGIN_EXPORT` macro in `Transport.cpp` and `Server.cpp`.
- `<ID>` is the uppercase directory id, used as the `<ID>_LIVE` environment variable.
- `<brokerImage>`, `<brokerPort>`, `<ggHost>`, `<visionHost>`, and `<bindPort>` are chosen for this channel.
- `requestDestination` and `replyDestination` may be renamed to the channel's words. The parser in `Client.cpp`, the Readme, `pluginconfig.json`, and the `pairs.json` entry must use the same keys.

## Tree

```
communication-plugins/<id>/
├── CMakeLists.txt                          templates/CMakeLists.txt
├── Readme.md                               templates/Readme.md
├── vcpkg.json                              templates/vcpkg.json, only for the vcpkg variant
├── GraftcodePluginsInterfaces/             every header in interfaces/, byte for byte
├── <Stem>/
│   ├── CMakeLists.txt                      PluginCMakeLists.txt or PluginCMakeLists.vcpkg.txt
│   ├── Transport<Name>.h / .cpp
│   ├── <Name>Client.h / .cpp
│   └── <Name>Server.h / .cpp
└── <Stem>Test/
    ├── CMakeLists.txt                      templates/TestCMakeLists.txt
    └── <Name>TransportTests.cpp

communication-plugin-samples/<id>/
├── docker-compose.yml                      consumers or bind template
├── run.ps1
└── server/
    ├── Dockerfile
    ├── pluginconfig.json
    └── netapp.dll                          copied binary, never invented

communication-plugin-samples/e2e/<id>/docker-compose.yml
```

`interfaces/` holds `TransportPluginAbi.h`, `ITransport.h`, `IServer.h`, `TransportPluginExports.h`, `PendingReplies.h`, and `_common.h`. Copy all six. Do not edit them.

The root `CMakeLists.txt` includes `../cmake/StaticPluginRuntime.cmake` and `../cmake/InstallPluginRuntime.cmake`. Those files belong to the repository. They are not a plugin. `graftcode_prepare_static_runtime()` forces the static MSVC CRT (`/MT`) and, on Windows, the matching `*-windows-static` vcpkg triplet. `graftcode_install_plugin` installs the shared library without import libraries.

## Channel code

Keep `LoadConfig`, `IsPluginName`, the `255` prefix, `PendingReplies`, and the ABI exports. Implement only:

- `kDefaultPort` in `Client.cpp`
- `<Name>Client::EnsureConnected` and `Publish`, plus the receive loop that calls `pending_.Complete` or `pending_.Fail`
- `<Name>Server::start` and `stop`, and `DecodeInbound`
- Join group `graft` when one consumer must receive each message. Skip that join on a fan-out channel.

`CreateTransport` and `configure` stay free of connections. `start` connects the gateway. The first `SendCommand` connects the client.

Set `builtin-baseline` in `vcpkg.json` to the commit of the vcpkg checkout used by CI (`VCPKG_INSTALLATION_ROOT`). Do not add `VCPKG_OVERLAY_TRIPLETS`.

## Sample and ports

Save `templates/run.ps1` unchanged. `PLUGIN_NAME` passed to the Dockerfile is `<id>`. The image downloads `gg` and `<id>-linux-<arch>.tar.gz`. Inside the container the Gateway listens on `10301` and Graft Vision on `10401`.

Read `README.md` and `communication-plugin-samples/README.md` before choosing ports. Take the next unused broker port, the next unused Gateway host port in the `103xx` range, and the next unused Vision host port in the `104xx` range. Do not reuse a port those files already list.

Competing consumers use `templates/docker-compose.consumers.yml`. Only `server` publishes `<ggHost>:10301` and `<visionHost>:10401`. `pluginconfig.json` uses the compose service name `broker` as `host`.

Fan-out: still three gateways, each with its own `requestDestination`. Mount a separate `pluginconfig.json` on `server`, `server-2`, and `server-3`.

Bind: use `templates/docker-compose.bind.yml`. One gateway, no broker, and publish `<bindPort>:<bindPort>`. Do not add an e2e compose file. The harness starts the gateway, which binds the port.

`server/netapp.dll` cannot be produced from this skill. Copy it from any `communication-plugin-samples/*/server/netapp.dll` that already exists. If none exists, say so and leave the sample without an invented DLL.

## End-to-end

Merge `templates/pairs-entry.json` into `communication-plugin-samples/e2e/pairs.json` under `plugins`. Replace the placeholder `port` value `0` with `<brokerPort>`. `callees.netcore` and `callees.python` use different destinations. The keys are the same keys `LoadConfig` reads.

Add `callerGroupIds` only when a caller must not use the gateway group `graft`:

```json
"callerGroupIds": {
  "dotnet": "graft-client-dotnet",
  "java": "graft-client-java",
  "node": "graft-client-node"
}
```

`Run-PluginPairs.ps1` waits until each gateway TCP port is open. That is enough when a listening socket means the consumer is ready. Add another wait only when the process can listen before it consumes. The harness already does this for five signals:

- callee field `tube` calls `Wait-BeanstalkWatcher`
- callee field `procedure` calls `Wait-CrossbarRegistration` on `gg-stdout.log`
- callee field `service` calls `Wait-MalamuteOffer` on `gg-stdout.log`
- callee field `requestQueue` calls `Wait-BullConsumers` for the number of such callees
- plugin id `activemq` calls `Wait-ActivemqConsumers` for each callee `queue`

A new signal gets one function and one call next to those blocks. Do not add a wait that only checks the broker port.

The harness runs .NET to .NET, Java to .NET, and Node to Python. Each must exit 0 and return `3`. Do not run it unless the user asks.

## Docs

In the root `README.md`:

- Add a row to `## Pick a plugin`: `[<id>](communication-plugins/<id>/Readme.md)`, the channel, `request/reply` (or `request/reply and one-way` when that mode was requested), the sample link, and the Readme link.
- Add one sentence to the paragraph that starts `Use RabbitMQ or Kafka`. Say when to choose this plugin and how competing gateways share work.
- Add a `## Gateway config` example. The object is the plugin config passed to `gg --config`. State that Linux and macOS set `name` to `lib<Stem>`.

```json
{
  "name": "<Stem>",
  "host": "localhost",
  "port": 0,
  "requestDestination": "graft.requests",
  "replyDestination": "graft.replies",
  "rpcTimeoutMs": 30000
}
```

In `communication-plugin-samples/README.md`, add a bullet under `Available samples` with the image, broker host port, Gateway host port, and Vision host port. A one-shot init container, if this broker needs topics or queues created before the gateways start, is documented next to the existing init services. Its expected state after success is `Exited (0)`.

Leave payment plugins and observability out of this work. They are not transport plugins.

## Release workflow

A standard in-process plugin under `communication-plugins/<id>/` with a root `CMakeLists.txt` is auto-discovered by `.github/scripts/detect-changed-plugins.sh` and built by the default workflow arm. No workflow edit is needed when the artifact stem is `<Capitalized>Plugin`. If the stem differs, add a one-line override next to `servicebus` and `pubsub`. A vcpkg or otherwise custom plugin still needs an arm from `templates/release-case.sh`. The workflow already packages `ARTIFACT_PATH`. Do not add a second packaging step.

## Done

The plugin is complete when the files listed in `SKILL.md` are written, Release `ctest` passes without a broker, and `<id>` appears in the root README, the samples README, `pairs.json`, and the release matrix. Commit only when the user asks.
