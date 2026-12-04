import { ConfigPriority, RuntimeBridge } from 'hypertube-nodejs-sdk'

const [configPath, key, typeName, method, invocation, expectedText] = process.argv.slice(2)
if (!expectedText) {
  console.error('usage: node caller.mjs <configPath> <initializeRc> <type> <method> <instance|static> <expected>')
  process.exit(2)
}

RuntimeBridge.addConfig(ConfigPriority.User, configPath)
const ctx = RuntimeBridge.initializeRc(key)
const type = ctx.getType(typeName)
const pending = invocation === 'static'
  ? type.invokeStaticMethod(method, 1, 2).execute()
  : type.createInstance().invokeInstanceMethod(method, 1, 2).execute()
const raw = (await pending).getValue()
const actual = Number(raw)
const expected = Number(expectedText)
if (actual !== expected) {
  console.error(`expected ${expected} but got ${actual}`)
  process.exit(1)
}
console.log(actual)
