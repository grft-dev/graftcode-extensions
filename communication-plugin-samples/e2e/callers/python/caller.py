"""Python caller. The three e2e pairs do not run this program."""

from __future__ import annotations

import sys

from hypertube.sdk import RuntimeBridge
from hypertube.sdk.configuration import ConfigPriority


def main() -> int:
    if len(sys.argv) < 7:
        print(
            "usage: caller.py <configPath> <initializeRc> <type> <method> <instance|static> <expected>",
            file=sys.stderr,
        )
        return 2

    config_path, key, type_name, method, invocation, expected_text = sys.argv[1:7]
    expected = int(expected_text)
    RuntimeBridge.add_config(ConfigPriority.User, config_path)
    ctx = RuntimeBridge.initialize_rc(key)
    graft_type = ctx.get_type(type_name)
    if invocation == "static":
        raw = graft_type.invoke_static_method(method, 1, 2).execute().get_value()
    else:
        raw = graft_type.create_instance().invoke_instance_method(method, 1, 2).execute().get_value()
    actual = int(raw)
    if actual != expected:
        print(f"expected {expected} but got {actual}", file=sys.stderr)
        return 1
    print(actual)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
