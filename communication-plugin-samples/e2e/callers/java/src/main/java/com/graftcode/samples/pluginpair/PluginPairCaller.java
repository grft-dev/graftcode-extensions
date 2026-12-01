package com.graftcode.samples.pluginpair;

import com.hypertube.sdk.RuntimeBridge;
import com.hypertube.sdk.configuration.ConfigPriority;

public final class PluginPairCaller {
    private PluginPairCaller() {
    }

    public static void main(String[] args) throws Exception {
        if (args.length < 6) {
            System.err.println("usage: PluginPairCaller <configPath> <initializeRc> <type> <method> <instance|static> <expected>");
            System.exit(2);
        }

        var configPath = args[0];
        var key = args[1];
        var typeName = args[2];
        var method = args[3];
        var invocation = args[4];
        var expected = Integer.parseInt(args[5]);

        RuntimeBridge.addConfig(ConfigPriority.User, configPath);
        var ctx = RuntimeBridge.initializeRC(key);
        var type = ctx.getType(typeName);
        Object raw = "static".equals(invocation)
                ? type.invokeStaticMethod(method, 1, 2).execute().getValue()
                : type.createInstance().invokeInstanceMethod(method, 1, 2).execute().getValue();
        var actual = ((Number) raw).intValue();
        if (actual != expected) {
            System.err.printf("expected %d but got %d%n", expected, actual);
            System.exit(1);
        }
        System.out.println(actual);
    }
}
