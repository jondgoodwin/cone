"""Writes packages/format/tests/floatparse.cone and .out: strings read by f64.parse, bits from Python's float()."""
import random, struct, sys, os
random.seed(1547)
cases = [
    "0", "-0", "0.0", "-0.0", "0e999", "1", "-1", "+1", "1.5", "0.1", "0.3", "123456789", ".5", "5.", "1e0",
    "4.9406564584124654e-324", "5e-324", "2.4703282292062327e-324", "2.4703282292062328e-324", "1e-325", "1e-400",
    "2.2250738585072009e-308", "2.2250738585072014e-308", "1.7976931348623157e308", "1.7976931348623158e308",
    "1.7976931348623159e308", "1e308", "1e309", "-1e309", "9e999",
    "9007199254740992", "9007199254740993", "9007199254740994", "9007199254740995", "9007199254740996",
    "9007199254740993.0", "9007199254740992.9999", "18014398509481984", "18014398509481985", "18014398509481986",
    "18014398509481987", "36028797018963968", "36028797018963969", "36028797018963971",
    "0.1234567890123456", "0.12345678901234567", "123456789012345678", "1234567890123456789", "12345678901234567890",
    "0.00000000000000000000123", "12345678901234567890123456789", "3.14159265358979323846264338327950288",
    "1e22", "1e23", "9.999999999999999e22", "8.41e21", "8.5e-5", "1.7e-5", "4.35e-322", "0.000001", "1e15",
    "123456789e-30", "123456789e30", "1.00000000000000011102230246251565404236316680908203125",
    "1.00000000000000011102230246251565404236316680908203126", "1.00000000000000011102230246251565404236316680908203124",
    "2.00000000000000011102230246251565404236316680908203125", "6.02214076e23", "1.602176634e-19",
    "00000000000000000000000001", "0.000000000000000000000000001", "1E5", "1e+5", "1e-5", "-123.456E+2",
    "7.2057594037927933e16", "9223372036854775807", "18446744073709551615", "18446744073709551616",
    "8.98846567431158e307", "2.2250738585072011e-308", "2.225073858507201e-308", "1e-310", "1e-320", "3e-323",
]
for p in range(1, 20):
    cases.append("1" + "0" * p)
    cases.append(str(10 ** p - 1))
for q in (-342, -343, -330, -324, -300, -100, -23, -22, -21, 21, 22, 23, 24, 100, 289, 300, 308, 309):
    for w in ("1", "9", "5", "1234567890123456789", "9007199254740993", "4503599627370497"):
        cases.append(f"{w}e{q}")
for i in range(1500):
    nd = random.choice([1, 3, 8, 15, 16, 17, 17, 18, 19, 19, 20, 22])
    w = random.randrange(10 ** (nd - 1), 10 ** nd)
    q = random.choice([random.randint(-30, 30), random.randint(-345, 310), random.randint(-330, -290)])
    cases.append(f"{w}e{q}")
# halfway cases: exact midpoints between two floats, for several exponents
for k in range(-40, 40):
    for m in (2 ** 52 + 1, 2 ** 53 - 1, 2 ** 52 + 12345):
        mid = (2 * m + 1)  # (2m+1) * 2^(k-1) is halfway between m*2^k and (m+1)*2^k
        e = k - 1
        if e >= 0:
            s = str(mid * 2 ** e)
        else:
            # exact decimal of mid / 2^-e
            s = str(mid * 5 ** -e)
            digits = s.rjust(-e + 1, "0")
            s = digits[:len(digits) + e] + "." + digits[len(digits) + e:]
        cases.append(s)
        cases.append(s + "1")


def bits_text(s):
    try:
        v = float(s)
    except OverflowError:
        return "too large"
    if v in (float("inf"), float("-inf")):
        return "too large"
    b = struct.unpack("<Q", struct.pack("<d", v))[0]
    return str(b)


def main():
    here = os.path.dirname(os.path.abspath(sys.argv[0]))
    out = sys.argv[1]
    lines = []
    outs = []
    for s in cases:
        lines.append(f'  show("{s}");')
        outs.append(f"{s} {bits_text(s)}")
    src = f"""// f64.parse against Python's float() (which rounds correctly): the bits of each answer, as a number, or "too large".
// The cases: zero and signs, the smallest and largest floats and the values just past them, halfway cases
// between two floats (which go to the even one), exact floats, 17 to 22 digit text, and powers of ten from the
// lowest to the highest an f64 reads, so every route of the reader is taken. Written by
// core_float_parse_gen.py, which says how the expected text is made.

mod core_float_parse;

import stdio use *;

fn show(text: &str) {{
  printStr(text);
  printStr(" ");
  match f64.parse(text) {{
    case let Ok(v) {{ printUInt(v.bits()); }}
    case let Err(e) {{ printStr("too large"); }}
  }}
  printStr("\\n");
}}

fn main() i32 {{
{chr(10).join(lines)}
  0
}}
"""
    with open(os.path.join(out, "floatparse.cone"), "w", newline="\n") as f:
        f.write(src)
    with open(os.path.join(out, "floatparse.out"), "w", newline="\n") as f:
        f.write("\n".join(outs) + "\n")


main()
