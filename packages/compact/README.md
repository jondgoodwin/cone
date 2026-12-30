# compact

A small binary format on core's `Serialize` and `Deserialize`, of postcard's and bincode's kind: **no field names, integers as varints,
the fields of a record in the order the type declares them.** Any type that says `is Serialize` and `is Deserialize[Self]` goes to bytes
and back with no code of its own.

**Experimental.** The encoding may still change until row 1655's conclusions. It is not a stable wire format: do not store its bytes
for a later version of the package to read.

```cone
import compact use toCompact, fromCompact, toDescribed, fromDescribed;

let bytes = toCompact(&Point(3i32, -4i32));          // List[u8]: 06 07
let back = fromCompact[Point](bytes.view());          // Result[Point, DataError]
```

Two modes, each a `Serializer`/`Deserializer` pair:

| | write | read | what it is |
|---|---|---|---|
| positional | `toCompact(&v)` | `fromCompact[T](bytes)`, `fromCompactIn[T](bytes, region)` | the smallest form; the reader must read the type that was written |
| self-describing | `toDescribed(&v)` | `fromDescribed[T](bytes)`, `fromDescribedIn` | every value starts with a kind byte, every record carries its field names (CBOR's way): read by name, in any order, skipping what the type lacks |

## The encoding, positional mode

`varint` is LEB128: seven bits per byte, low bits first, the high bit set on every byte but the last. `zigzag(n)` maps a signed number to
an unsigned one: `n >= 0` gives `2n`, `n < 0` gives `-2n - 1` (so 0, -1, 1, -2 are 0, 1, 2, 3).

| value | bytes |
|---|---|
| bool | one byte, 0 or 1 |
| unsigned integer (any width) | varint (at most 10 bytes) |
| signed integer (any width) | varint of the zigzag |
| `f32` | the 4 bytes of its bits, little-endian |
| `f64` | the 8 bytes of its bits, little-endian (NaN payloads and the sign of -0 survive) |
| text | varint byte length, then the UTF-8 bytes |
| `Option` | `00` for None; `01` then the value for Some (so `Some(0)` is `01 00`) |
| list, and any collection written as a sequence | varint count, then each item |
| map | varint count, then key, value, key, value, ... |
| record (struct) | the fields in declaration order, no count, no names |
| enum | varint variant index (declaration order), then the payload if it has one |

**A worked example.** `struct Item { id: u64; name: Option[String]; flags: List[bool]; }` holding `Item(300, Some("hi"), [true, false])`:

```
AC 02        id = 300: 300 = 0b1_0010_1100 -> low 7 bits 010 1100 with the high bit set (AC), then 10 (02)
01 02 68 69  name = Some, a length of 2, the bytes 'h' 'i'
02 01 00     flags = a count of 2, true, false
```

Nine bytes, with no names and no counts for the record. `Point(3, -4)` is `06 07` (zigzag 3 = 6, zigzag -4 = 7).

## The encoding, self-describing mode

Every value starts with a tag byte:

| tag | kind | then |
|---|---|---|
| 0 | none | |
| 1, 2 | false, true | |
| 3 | unsigned integer | varint |
| 4 | signed integer | varint of the zigzag |
| 5, 6 | `f32`, `f64` | 4 or 8 bytes, little-endian |
| 7 | text | varint length, bytes |
| 8 | bytes | varint length, bytes |
| 9 | sequence | varint count, then each item (each with its tag) |
| 10 | map | varint count, then key, value, ... |
| 11 | record | varint field count, then for each field: a text (tag 7) with its name, and the value |
| 12 | enum variant without payload | varint index, then its name as a varint length and bytes |
| 13 | enum variant with payload | varint index, name as above, then the value |

An Option that holds a value is just the value (Some is transparent); None is tag 0. `Point(3, -4)` is
`0B 02 | 07 01 78 | 04 06 | 07 01 79 | 04 07`: a record of 2, the name "x" and the signed 3, the name "y" and the signed -4.
A reader finds fields by name (so any order), skips a field the type lacks, reads a missing `Option` field as None, accepts either
integer tag when the number fits, and refuses a value of the wrong kind with a type error.

## What a read checks

A malformed input is a `DataError` (with the byte offset), never a panic and never a read past the end of the bytes.

- **Lengths**: every length or count is checked against the bytes that remain before anything is allocated or read.
- **Text**: must be valid UTF-8.
- **Bool and Option tags**: anything but 0 or 1 is refused. A variant index past the enum's last variant is refused.
- **Varints**: must be in their shortest form (a trailing `00` continuation is refused, so a value has exactly one encoding), at most 10 bytes, and
  must fit 64 bits. A number that does not fit the target width (300 as a `u8`) is a range error.
- **Nesting**: 256 levels at most, so a chain of nested values cannot overflow the stack.
- **The end**: `fromCompact` and `fromDescribed` refuse bytes left after the value.

The package tests read every prefix of encoded values and 20,000 randomly changed bytes in both modes and require an answer for each, no panic.

## Limits

- A list of values that take no bytes in the positional mode (a struct with no fields) is written, but is not read back: the reader
  checks a count against the bytes that remain, on the guess that each item takes at least one.
- `Serializer.bytes` is written (a varint length and the bytes) but core has no reading pair for it, so no type reads it back; a `List[u8]` is written as a sequence of numbers.
- An enum's variants are found by name only in the self-describing mode; the positional mode relies on the declaration order, so
  **adding or reordering a field or variant changes the bytes**. This is what "no names" costs; the self-describing mode is the answer.

## What is in core for it

Five new methods on core's traits, each with a default, so `json`, `toml` and every other format are unchanged: `Serializer.float32` (an `f32` is 4
bytes, not 8), `Serializer.some` (called before the value of a Some, so a positional format can tell `Some(0)` from None), and on the reading
side `Deserializer.readFloat32`, `readSome` and `beginRecordOf(typeName, count)` (the field count a type has, known at compile time, so a record
needs no count byte). Two more let a record made only of floats (`f32` and `f64` fields, or such records, with no padding) go as one piece,
in the positional mode with the same bytes: `Serializer.floatBlock` and `Deserializer.floatBlockInto`.

## Schemas from types

Does the language give a type's description without a value in hand? For a struct, yes: `#fields(T)` names each field and its type at
compile time, so a generic `describe[T]()` could write the schema once. For an enum, no: its variants exist only in the table the compiler
writes inside the generated `deserialize`, so a schema from an enum type needs the compiler. Not built.
