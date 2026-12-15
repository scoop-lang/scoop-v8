function add(a, b) { return a + b; }

function fromHost(n) {
  const invoke = host;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke(i & 255, 1);
  return sum;
}

function fromPair(n) {
  const invoke = pair;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke(i & 255, 1);
  return sum;
}

function kernel(n) {
  const imul = Math.imul;
  let state = 123;
  const a = new Uint32Array(1024);
  for (let i = 0; i < n; ++i) {
    state = (imul(state ^ a[i & 1023], 1664525) + 1013904223) | 0;
    a[(i + 11) & 1023] = state;
  }
  return state;
}

var box = { answer: 42 };

function sumBytes(bytes) {
  let sum = 0;
  for (let i = 0; i < bytes.length; ++i) sum += bytes[i] + 1;
  return sum;
}

function hostBatches(n) {
  const run = hostSum;
  const bytes = new Uint8Array(4096);
  for (let i = 0; i < bytes.length; ++i) bytes[i] = i & 255;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += run(bytes);
  return sum;
}
