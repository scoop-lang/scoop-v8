'use strict';
const vm = require('node:vm');
const now = process.hrtime.bigint;
const start = now();
const context = vm.createContext();
const opened = now();
const first = vm.runInContext('21+21', context);
const evaluated = now();
if (process.argv[2] === 'cold') {
  console.log(first);
  process.exit(0);
}
console.log('open', Number(opened - start), 1, 1);
console.log('first', Number(evaluated - opened), 1, first);
const addon = require('../.build/addon.node');
context.host = addon.host;
context.pair = addon.host;
context.hostSum = addon.hostSum;
vm.runInContext(require('node:fs').readFileSync(__dirname + '/workload.js', 'utf8'), context);
const script = new vm.Script('21+21');
const box = vm.runInContext('box', context);
const data = new Uint8Array(65536).fill(7);

function record(name, n, measure) {
  measure(Math.floor(n / 5));
  const before = now();
  const sum = measure(n);
  const elapsed = now() - before;
  console.log(name, Number(elapsed), n, sum);
}

function repeat(n, fn) {
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += fn(i);
  return sum;
}

for (let i = 0; i < 6; ++i) context.kernel(500000);
record('kernel', 4000000, n => context.kernel(n));
record('eval', 10000, n => repeat(n, () => vm.runInContext('21+21', context)));
record('compiled', 50000, n => repeat(n, () => script.runInContext(context)));
record('property', 100000, n => addon.loop(box, n, 2));
record('named', 50000, n => addon.loop(context, n, 1));
record('to_js', 100000, n => addon.loop(context.add, n, 0));
record('to_host', 100000, n => context.fromHost(n));
record('pair_host', 100000, n => context.fromPair(n));
const input = Uint8Array.from({length:4096}, (_, i) => i & 255);
record('batch_js', 4096 * 256, n => repeat(Math.floor(n/4096), () => context.sumBytes(new Uint8Array(input))));
record('batch_host', 4096 * 256, n => context.hostBatches(Math.floor(n/4096)));
const reuse = new Uint8Array(data);
const output = new Uint8Array(data.length);
record('reuse_bytes', 512, n => repeat(n, i => {
  reuse.set(data);
  output.set(reuse);
  return output[i % 65536];
}));
record('bytes', 512, n => repeat(n, i => new Uint8Array(new Uint8Array(data))[i % 65536]));
record('cycles', 40, n => repeat(n, () => vm.runInNewContext('1+1')));
