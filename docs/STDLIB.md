# Standard library

The standard library is a handful of ordinary Hakuba modules in `std/`. They are
embedded into the compiler at build time and imported as `import "std/name"`.
Pass `--std DIR` to the compiler to read them from a directory instead (handy
when working on the library itself).

## std/io

Output through the Raicho runtime helpers `rt_write` and `rt_exit`.

| Function | Description |
| --- | --- |
| `write(fd: i64, s: []u8)` | write bytes to a file descriptor |
| `print(s)`, `println(s)` | standard output |
| `eprint(s)`, `eprintln(s)` | standard error |
| `print_int(v: i64)`, `println_int(v)` | signed decimal |
| `print_uint(v: u64)` | unsigned decimal |
| `print_bool(b)` | `true` / `false` |
| `exit(code: i64)` | terminate the process |

## std/mem

A bump allocator over a 1 MiB static heap, plus byte slice helpers.

| Function | Description |
| --- | --- |
| `alloc(n: i64) -> *u8` | `n` zeroed bytes aligned to 16; traps when the heap is full |
| `bytes(n: i64) -> []u8` | allocate a byte slice |
| `reset()` | forget every allocation |
| `used() -> i64` | bytes handed out so far |
| `copy(dst, src: []u8) -> i64` | copy `min(len)` bytes |
| `fill(dst: []u8, b: u8)`, `zero(dst)` | set bytes |
| `eq(a, b: []u8) -> bool` | byte equality |

Memory is never freed individually: allocate what a phase needs, then `reset()`.

## std/str

Helpers for byte strings.

| Function | Description |
| --- | --- |
| `is_digit is_alpha is_upper is_lower is_space(c: u8) -> bool` | ASCII classes |
| `to_upper(c)`, `to_lower(c)` | ASCII case mapping |
| `eq(a, b)` | equality |
| `starts_with(s, p)`, `ends_with(s, p)`, `contains(s, sub)` | tests |
| `find(s, sub) -> i64` | index of the first match or -1 |
| `trim(s) -> []u8` | strip ASCII whitespace at both ends (a view, no copy) |
| `parse_int(s, out: *i64) -> bool` | decimal parsing with overflow detection |

## std/math

| Item | Description |
| --- | --- |
| `pi`, `e` | constants |
| `min max clamp abs` | on `i64`; `abs` traps for the minimum value |
| `gcd lcm ipow is_prime` | integer helpers |
| `fmin fmax fpow` | `f64` helpers (`fpow` takes an integer exponent) |

Use the built-ins `sqrt`, `floor`, `ceil`, `trunc`, `round` and `fabs` for the
operations the hardware provides directly.

## std/fmt

| Function | Description |
| --- | --- |
| `print_f64(x, decimals)`, `println_f64(x, decimals)` | fixed point, 0 to 9 decimals, `nan` and `inf` handled |
| `print_hex(v: u64)` | lower case hexadecimal without prefix |

## std/assert

| Function | Description |
| --- | --- |
| `panic(msg)` | print `panic: msg` to standard error and trap |
| `assert(cond, msg)` | panic when `cond` is false |
| `assert_eq(got, want, msg)` | compare two `i64` values |

## std/os

| Function | Description |
| --- | --- |
| `cstr(p: *u8) -> []u8` | view a NUL terminated string |
| `arg(argv: **u8, i: i32) -> []u8` | the i-th command line argument |
| `exit(code)` | same as `io.exit` |
