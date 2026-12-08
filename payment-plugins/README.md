# Payment plugins

Native payment provider plugins for Graftcode Gateway. The Gateway core implements the agent payment protocol (x402 over MCP) and loads one plugin per payment service through the C ABI in `GraftcodePluginsInterfaces/PaymentProviderAbi.h` (`LoadLibrary`/`dlopen`, JSON in and out). A plugin never sees the MCP protocol; it reads the price of a provider offer, creates a checkout session for a quote and verifies it.

| Plugin | Plugin id | Service | Platforms | Docs |
|---|---|---|---|---|
| [zevio](zevio/Readme.md) | `payment.zevio` | Zevio checkout links (BLIK, card) | Windows, Linux, macOS | [Readme](zevio/Readme.md) |

Each plugin keeps its own copy of `GraftcodePluginsInterfaces/PaymentProviderAbi.h`, as the communication plugins do with their interface headers. The source of truth is `src/GraftcodeGateway/Payments/PaymentProviderAbi.h` in graftcode-gateway; the copies must stay identical to it.

[Payment Plugins Release](../.github/workflows/payment-plugins-release.yml) configures, builds, and publishes a `plugin-runtime` archive on `windows-latest`, `windows-11-arm`, `ubuntu-22.04`, `ubuntu-22.04-arm`, `macos-26-intel`, and `macos-15`. A separate `rhel-8-x64` job builds the Linux x64 plugin for old glibc (EL8, glibc 2.28) in an `almalinux:8` container with GCC Toolset 14 and a static C++ runtime ([build_el8_compat.sh](scripts/build_el8_compat.sh)). It runs the plugin unit tests and fails if a shared library needs GLIBC newer than 2.28 or any `GLIBCXX_`/`CXXABI_` symbol. Run it locally from the repository root with `docker run --rm -v "$PWD:/work" -w /work almalinux:8 bash payment-plugins/scripts/build_el8_compat.sh zevio`.
