function fromHost(n) {
  const invoke = host;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke(i & 255, 1);
  return sum;
}

function fromFraction(n) {
  const invoke = host;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke((i & 255) + 0.25, 0.5);
  return sum;
}

function fromText(n) {
  const invoke = host;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke("ABC", "defg");
  return sum;
}

function fromBig(n) {
  const invoke = host;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke(40n, 2n);
  return sum;
}

function fractionalToInt(n) {
  const invoke = host;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke((i & 255) + 0.5, 0.5);
  return sum;
}

function intToFraction(n) {
  const invoke = host;
  let sum = 0;
  for (let i = 0; i < n; ++i) sum += invoke((i & 255), 0.75);
  return sum;
}
