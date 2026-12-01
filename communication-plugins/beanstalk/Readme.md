# Beanstalk Plugin

This plugin carries Graftcode Gateway calls over [beanstalkd](https://github.com/beanstalkd/beanstalkd). It implements `Hypertube::Native::Interfaces::ITransport` and `GraftcodeGateway::IServer`, and exports the transport C ABI `CreateTransport` / `DestroyTransport` / `TransportSendCommand` / `TransportFreeBuffer` (`GraftcodePluginsInterfaces/TransportPluginAbi.h`) and `CreateServer` / `DestroyServer`.

It is written in C++. CMake FetchContent builds nlohmann/json `v3.12.0` into the plugin. The beanstalkd protocol is implemented in-process; there is no third-party beanstalk client and no vcpkg manifest.

The release archive contains only the plugin shared library (`BeanstalkPlugin.dll`, `libBeanstalkPlugin.so`, or `libBeanstalkPlugin.dylib`). On Windows the MSVC CRT is static (`/MT`), so the VC++ Redistributable is not required. Clients do not install another runtime for this plugin.

Each side keeps one TCP connection and serializes protocol commands with a mutex. `TransportSendCommand` may run concurrently: replies are matched by correlation id.

Request/reply uses one job per call:

1. The job body is `correlation-id\nreply-tube\n` followed by the graft bytes. Those bytes may contain newlines and NUL bytes.
2. The client `use`s the request tube (`graft.requests` by default) and `put`s the job at priority 0, delay 0, and a TTR taken from `rpcTimeoutMs` (rounded up to whole seconds).
3. Each client watches its own reply tube, `graft.replies.<instance>`.
4. The gateway `watch`es the request tube, `reserve-with-timeout`, runs `processMessage`, `use`s the reply tube from the header, `put`s the response, and `delete`s the request job.
5. The client `reserve-with-timeout` on its reply tube until that correlation id arrives, or `rpcTimeoutMs` elapses (default `30000`).

A fresh beanstalkd connection watches the tube `default`. After `watch` on the request or reply tube, the plugin `ignore`s `default`, so the worker does not reserve unrelated jobs. Tubes are created on the first `use` or `watch`. There is no one-way mode.

## Build

```bash
git clone https://github.com/grft-dev/graftcode-extensions.git
cd graftcode-extensions/communication-plugins/beanstalk

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output:

- Windows: `communication-plugins/beanstalk/build/BeanstalkPlugin/BeanstalkPlugin.dll` — config `"name": "BeanstalkPlugin"`. The VC++ runtime is linked in (`/MT`); the VC++ Redistributable is not required.
- Linux/macOS: `communication-plugins/beanstalk/build/BeanstalkPlugin/libBeanstalkPlugin.so` or `.dylib` — config `"name": "libBeanstalkPlugin"`

Download `gg` from https://github.com/grft-dev/graftcode-gateway/releases/.

## Local broker

`communication-plugins/beanstalk/Dockerfile` is `schickling/beanstalkd` (protocol port `11300`).

```bash
docker build -t graftcode-beanstalkd .
docker run -d --name graftcode-beanstalkd -p 11300:11300 graftcode-beanstalkd
```

Or directly:

```bash
docker run -d --name graftcode-beanstalkd -p 11300:11300 schickling/beanstalkd
```

The compose sample is in [`communication-plugin-samples/beanstalk`](../../communication-plugin-samples/beanstalk).

## Gateway

`pluginConfig.json`:

```json
{
  "name": "BeanstalkPlugin",
  "host": "localhost",
  "port": 11300,
  "tube": "graft.requests",
  "rpcTimeoutMs": 30000
}
```

`queue` is an alias of `tube`.

```powershell
./gg .\netapp.dll --config .\pluginConfig.json
```

Open `http://localhost:81/GV` to install the generated package, or call the Gateway from .NET with the Hypertube SDK (see [Client configuration](#client-configuration)).

## Client configuration

A .NET client can call the gateway through the Hypertube SDK. The client config has no `runtime` or `host` keys; the plugin carries the transport. Host `localhost` and port `11300` match [communication-plugin-samples/beanstalk](../../communication-plugin-samples/beanstalk).

```json
{
  "configurations": {
    "graft.nuget.netapp": {
      "plugin": {
        "name": "BeanstalkPlugin",
        "host": "localhost",
        "port": 11300,
        "tube": "graft.requests",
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
| `name` | yes | `BeanstalkPlugin` or `libBeanstalkPlugin`. |
| `host` | no | Broker hostname. Default `localhost`. |
| `port` | no | beanstalkd port. Default `11300`. |
| `tube` | no | Request tube. Default `graft.requests`. `queue` is an alias; `tube` wins when both are set. |
| `rpcTimeoutMs` | no | Client wait for a matching reply, and the job TTR. Default `30000`. |

## Tests

Smoke tests do not need a broker. A live echo (`SendCommand` once, request job deleted) runs only when `BEANSTALK_LIVE=1` and beanstalkd is already listening on `127.0.0.1:11300`. The CI workflow does not start a broker.
