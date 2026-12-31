function check(c, m) { if (!c) throw new Error("FAIL " + m); }
// tables that grow, shrink after collections, grow again, deletes and the hash
let keep = [];
for (let round = 0; round < 30; ++round) {
  for (let i = 0; i < 2000; ++i) { const o = { a: i }; if (i % 3) o.b = i; if (i % 5 == 0) { for (let k = 0; k < 20; ++k) o["k" + k] = k; delete o.k3; } keep.push(o); }
  let junk = []; for (let i = 0; i < 20000; ++i) junk.push({ x: i, y: [i] });   // makes collections happen
  for (const o of keep) { o["r" + round] = round; }
  if (keep.length > 20000) keep = keep.slice(10000);
}
for (const o of keep) { check(typeof o.a === "number", "a"); if (o.a % 3) check(o.b === o.a, "b"); if (o.a % 5 == 0) { check(o.k19 === 19 && !("k3" in o), "k"); } }
const last = keep[keep.length - 1]; check(Object.keys(last).at(-1) === "r29", "order " + Object.keys(last).join());
const big = {}; for (let i = 0; i < 5000; ++i) big["p" + i] = i; for (let i = 0; i < 5000; i += 2) delete big["p" + i];
let junk2 = []; for (let i = 0; i < 100000; ++i) junk2.push({ i });
for (let i = 1; i < 5000; i += 2) check(big["p" + i] === i, "big " + i);
check(Object.keys(big).length === 2500, "big keys");
for (let i = 0; i < 3000; ++i) big["q" + i] = i; check(big.q2999 === 2999 && big.p4999 === 4999, "regrow");
const arr = []; arr[100000] = 1; arr.foo = 2; check(arr.foo === 2 && arr[100000] === 1, "sparse");
"ok";
