# ABI and lowering

How Hakuba constructs map onto the Raicho IR. This matters when you link Hakuba
with C or look at the IR with `--emit rcht`.

## Scalar types

| Hakuba | IR |
| --- | --- |
| `bool` | `i8` (0 or 1) |
| `i8`/`u8`, `i16`/`u16`, `i32`/`u32`, `i64`/`u64` | `i8`, `i16`, `i32`, `i64` (signedness lives in the operations) |
| `f32`, `f64` | `f32`, `f64` |
| `*T`, `fn(...)`, `nil` | `ptr` |
| enum types | the integer base type |

## Aggregates

Structs, arrays, slices and tuples live in memory; the IR only ever sees their
addresses.

- **Layout** follows C: fields in declaration order, natural alignment, size
  rounded up to the alignment. A slice is `{ ptr: *T at offset 0, len: i64 at offset 8 }`
  (16 bytes, alignment 8). A tuple is a struct with fields `_0`, `_1`, ...
- **Parameters.** The caller copies the argument into a temporary and passes its
  address; the callee owns that copy.
- **Results.** A function returning an aggregate receives a hidden first
  parameter, the address where the result must be stored, and returns `void`.

Because of this convention, **extern functions may only take and return
scalars**; wrap aggregates in pointers when talking to C.

## Calls

Functions use the Raicho `C` calling convention, so scalar-only functions are
callable from C and can call C directly. Variadic extern functions are declared
with a variadic IR signature; narrow integers are widened to 32 bits and `f32`
to `f64` before the call.

## Symbols

| Entity | Symbol |
| --- | --- |
| function or global in the root file | its own name (`main`, `counter`) |
| function or global in another module | `module.name` (`math.gcd`) |
| method | `Type.method`, prefixed with the module for non-root modules |
| extern function | the plain name |
| string literal | `str.N` (internal, read-only data) |
| start-up code for global initialisers | `hk.init` (internal) |

`main` always has the C signature `i32 main()` or `i32 main(i32, ptr)`; a
`fn main()` without a result returns 0 on every path.

## Run-time checks and trap codes

Checks lower to a conditional branch to a block that executes the IR `trap`
instruction. On x86-64 that is `ud2`, so a Linux process dies with `SIGILL`
(shell status 132).

| Code | Cause |
| --- | --- |
| `0x48010001` | integer overflow (`+ - *`, unary `-`) |
| `0x48010002` | index or slice bounds |
| `0x48010003` | shift count out of range |
| `0x48010004` | `unreachable()` |
| `0x48010005` | `trap()`, `panic`, failed `assert` |

Division by zero and `MIN / -1` use the IR's own division trap. A null
dereference is a hardware fault, not a Hakuba check.

## Memory model

Locals are IR stack slots; Raicho's `mem2reg` pass turns the scalar ones into
SSA values. Every local starts zeroed. Aggregate temporaries are zeroed before
they are filled so that padding bytes are defined (the reference interpreter
reports reads of uninitialised memory, padding included).
