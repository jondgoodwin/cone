"""Writes fixedsmall.cone and fixedsmall.out (run in this folder: python fixedsmall_gen.py).

fixed(x, n) for n of 0 to 9, which a short path writes with two-word integer arithmetic, and for 10 and 12, which the
exact expansion writes: the expected text is Python's '%.nf' of the same float (exact, correctly rounded, half to
even), with the float given by its bits. The values are every kind of edge: zeros and signs, ties, near-ties, powers
of two across the range 2^-130 to 2^70, the limits where a result reaches 2^64, subnormals, the largest float, and
random floats of every magnitude."""
import random, struct

random.seed(1547)


def bits(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


values = [0.0, -0.0, 0.5, 1.5, 2.5, 0.125, 0.375, 0.625, 19.995, 1.005, 2.675, 0.045, 1e23, 1e22, 123456.789,
          0.1, 0.2, 0.3, 99.995, 9.5, 9.95, 0.9999999995, 0.99999999949, 1.0000000005, 5e-324, 2.2250738585072014e-308,
          1.7976931348623157e308, 4503599627370496.5, 4503599627370497.0, 9007199254740991.0, 9007199254740992.0,
          1.8446744073709552e19, 9.223372036854775808e18, 1.8446744073709552e10, 1.8446744073709552e9, 1e15, 1e16, 1e17]
for e in range(-130, 71, 3):
    values.append(2.0 ** e)
    values.append(2.0 ** e * 1.5)
    values.append(2.0 ** e * (2 - 2.0 ** -52))
for i in range(1, 60):
    values.append(i / 8.0)
    values.append(i / 16.0 + 0.001)
for i in range(300):
    values.append(random.random() * 10 ** random.randint(-12, 19))
    values.append(struct.unpack("<d", struct.pack("<Q", random.getrandbits(63) | (random.getrandbits(1) << 63)))[0])
values = [v for v in values if v == v and abs(v) != float("inf")]

lines, outs = [], []
for v in values:
    for n in (0, 1, 2, 3, 6, 9, 10, 12) if random.random() < 0.6 else (2,):
        b = bits(v)
        lines.append(f"  show({b}u64, {n}usize);")
        outs.append(f"{b} {n} {'%.*f' % (n, v)}")

src = f"""// fixed(x, n) for n of 0 to 9 (a short path with two-word integer arithmetic) and 10 and 12 (the exact
// expansion): each answer is Python's '%.nf' of the same float, correctly rounded, half to even. The floats are
// given by their bits: zeros of both signs, ties, near-ties, powers of two from 2^-130 to 2^70, results near 2^64,
// subnormals, the largest float, and random floats of every size. Written by fixedsmall_gen.py.

mod fixedsmall;

import stdio use *;
import collections use String;
import format use *;

fn show(b: u64, n: usize) {{
  var s = String();
  s <- fixed(f64.fromBits(b), n);
  printUInt(b);
  printStr(" ");
  printUInt(u64.from(n));
  printStr(" ");
  printStr(s.view());
  printStr("\\n");
}}

fn main() i32 {{
{chr(10).join(lines)}
  0
}}
"""
with open("fixedsmall.cone", "w", newline="\n") as f:
    f.write(src)
with open("fixedsmall.out", "w", newline="\n") as f:
    f.write("\n".join(outs) + "\n")
