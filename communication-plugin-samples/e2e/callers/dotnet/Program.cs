using Hypertube.Netcore.Sdk;
using Hypertube.Netcore.Sdk.Configuration;

if (args.Length < 6)
{
    Console.Error.WriteLine("usage: PluginPairCaller <configPath> <initializeRc> <type> <method> <instance|static> <expected>");
    return 2;
}

var configPath = args[0];
var key = args[1];
var typeName = args[2];
var method = args[3];
var invocation = args[4];
var expected = int.Parse(args[5]);

RuntimeBridge.AddConfig(ConfigPriority.User, configPath);
var rtmCtx = RuntimeBridge.InitializeRC(key);
var type = rtmCtx.GetType(typeName);
object? raw = invocation == "static"
    ? type.InvokeStaticMethod(method, 1, 2).Execute().GetValue()
    : type.CreateInstance().InvokeInstanceMethod(method, 1, 2).Execute().GetValue();

var actual = Convert.ToInt32(raw);
if (actual != expected)
{
    Console.Error.WriteLine($"expected {expected} but got {actual}");
    return 1;
}

Console.WriteLine(actual);
return 0;
