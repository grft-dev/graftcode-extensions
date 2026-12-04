---
name: build-communication-plugin
description: >-
  Builds a Graftcode Gateway communication plugin from the bundled contracts
  and file templates: C++ library, tests, Readme, Docker sample, end-to-end
  pair, docs, and release workflow. Use when adding a communication plugin,
  broker plugin, or Gateway transport that implements ITransport and IServer.
  Existing plugins are an optional check after the files are written, not a
  required source.
---

# Build a communication plugin

This skill is the source of the plugin. Do not open another plugin to learn the layout, the ABI, or the CMake. After the new files are written, the root README and `communication-plugin-samples/README.md` may be read to pick unused host ports. Comparing an existing plugin directory is optional and is limited to ports and the `name` stem.

Replace every `<id>`, `<Stem>`, `<Name>`, `<NAME>`, and `<ID>` in the templates before saving them into the tree. `<id>` is the lowercase directory (`nats`). `<Name>` is PascalCase (`Nats`). `<Stem>` is `<Name>Plugin`. `<NAME>` is `<Name>` in uppercase and is only the export-macro prefix (`NATS_PLUGIN_EXPORT`). `<ID>` is the directory id in uppercase (`NATS`).

## Names and delivery

- Windows config `name` is `<Stem>`. Linux and macOS library files use a `lib` prefix, and callers set `name` to `lib<Stem>`.
- Classes are `Transport<Name>`, `<Name>Client`, and `<Name>Server`, in namespace `Graftcode::Plugins::<Name>`.
- One shared request destination when one consumer receives each message. Join consumer group `graft` when the channel has queue groups or consumer groups.
- A fan-out channel, which delivers a copy to every subscriber, gives each gateway its own request destination. A shared reply destination is allowed. `PendingReplies` keeps the call whose correlation id matches.
- A socket the gateway binds gives each process its own port. The sample starts one gateway and no broker.
- Request/reply is the only mode. Add a one-way path, which publishes nothing when the reply destination is empty, only when the user asks for a channel that can drop the reply.
- Plaintext only. `LoadConfig` rejects a `tls` flag or a `tls` URL scheme. Add TLS only when the user asks.
- Default `rpcTimeoutMs` is `30000`. An empty `name` becomes `<Stem>`. Any other `name` than `<Stem>` or `lib<Stem>` is rejected.
- A response whose first byte is `255` is an error. `SendCommand` throws the remaining bytes as the message.
- `configure` and `CreateTransport` do not connect. `start` connects the gateway. The first `SendCommand` connects the client.

In-process codecs link only nlohmann/json and, on Windows, `ws2_32` when this plugin calls the socket API. A channel that needs a C++ client library uses the vcpkg variant instead of the in-process `CMakeLists.txt`. Do not add a `vcpkg.json` to an in-process plugin.

## Write the plugin

Copy [interfaces](interfaces/TransportPluginAbi.h) byte for byte into `communication-plugins/<id>/GraftcodePluginsInterfaces/`. Copy every header in that directory. Do not edit `TransportPluginAbi.h`, `ITransport.h`, `IServer.h`, `TransportPluginExports.h`, `PendingReplies.h`, or `_common.h`.

Fill these templates into the tree described in [reference.md](reference.md):

- [templates/CMakeLists.txt](templates/CMakeLists.txt) at the plugin root
- [templates/PluginCMakeLists.txt](templates/PluginCMakeLists.txt) or [templates/PluginCMakeLists.vcpkg.txt](templates/PluginCMakeLists.vcpkg.txt), plus [templates/vcpkg.json](templates/vcpkg.json) for the vcpkg variant
- [templates/TestCMakeLists.txt](templates/TestCMakeLists.txt)
- [templates/Transport.h](templates/Transport.h), [templates/Transport.cpp](templates/Transport.cpp)
- [templates/Client.h](templates/Client.h), [templates/Client.cpp](templates/Client.cpp)
- [templates/Server.h](templates/Server.h), [templates/Server.cpp](templates/Server.cpp)
- [templates/TransportTests.cpp](templates/TransportTests.cpp)
- [templates/Readme.md](templates/Readme.md)

`communication-plugins/cmake/StaticPluginRuntime.cmake` and `InstallPluginRuntime.cmake` are shared repository files, not a plugin. The root `CMakeLists.txt` includes them by relative path. `graftcode_prepare_static_runtime()` runs before `project()` and selects `/MT`. `graftcode_apply_static_crt()` runs after `project()`. `graftcode_install_plugin(<Stem>)` installs the shared library.

Implement `EnsureConnected`, `Publish`, the receive loop, and `DecodeInbound` for this channel. Leave the exported ABI, the `255` error prefix, `PendingReplies`, and the config parser as the templates write them.

`TransportSendCommand` may run concurrently on one channel. Buffers returned across the ABI are allocated in `TransportPluginExports.h` and released with `TransportFreeBuffer`.

## Write the package

- [templates/Dockerfile](templates/Dockerfile), [templates/run.ps1](templates/run.ps1), [templates/pluginconfig.json](templates/pluginconfig.json)
- [templates/docker-compose.consumers.yml](templates/docker-compose.consumers.yml) when consumers compete, or [templates/docker-compose.bind.yml](templates/docker-compose.bind.yml) when the gateway binds
- [templates/docker-compose.e2e.yml](templates/docker-compose.e2e.yml) and [templates/pairs-entry.json](templates/pairs-entry.json)
- [templates/release-case.sh](templates/release-case.sh)

`server/netapp.dll` is not generated from this skill. If any directory under `communication-plugin-samples` already contains `server/netapp.dll`, copy that binary. If none does, say so and do not invent a DLL.

Register the plugin in the root README, the samples README, `pairs.json`, and the release workflow as [reference.md](reference.md) specifies. `Run-PluginPairs.ps1` already waits until each gateway TCP port is open. Add another wait only when the process can listen before it consumes.

## Verify

From `communication-plugins/<id>`:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Smoke tests pass with no broker. The live echo runs only when `<ID>_LIVE` is `1`. Do not set it in CI. Do not run Docker or `Run-PluginPairs.ps1` unless the user asks. Do not commit unless the user asks.

## Additional resources

- Tree, docs edits, ports, harness waits, and the vcpkg release arm: [reference.md](reference.md)
