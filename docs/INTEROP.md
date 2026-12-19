# Working with C

Hakuba and C meet at the IR level: both compile to Raicho modules, and the
modules are merged by the IR linker, so no object files or system linker are
involved.

## Building the C front end

C support uses [rcc](https://github.com/raicho-ir/rcc), included as the
submodule `third_party/rcc`:

```sh
git submodule update --init --recursive
make rcc
```

`hakuba` looks for `rcc` in `$HAKUBA_RCC`, next to its own executable, in
`third_party/rcc/build/rcc` and on `PATH`.

## Calling C from Hakuba

`mathlib.c`:

```c
long c_mul3(long a) { return a * 3; }
long c_sum(const long *xs, long n) {
    long t = 0;
    for (long i = 0; i < n; i++) t += xs[i];
    return t;
}
```

`main.hkb`:

```
import "std/io"

extern fn c_mul3(a: i64) -> i64
extern fn c_sum(xs: *i64, n: i64) -> i64

fn main() {
    var data = [4]i64{1, 2, 3, 4}
    io.println_int(c_mul3(14))
    io.println_int(c_sum(&data[0], len(data)))
}
```

```sh
hakuba run main.hkb --link mathlib.c
```

`--link` accepts `.c` files (compiled by rcc), `.rchb` (binary IR) and `.rcht`
(text IR), and may be repeated.

## Calling Hakuba from C

Functions of the root module keep their own names, so C can declare and call
them:

```c
extern long square(long);
```

Keep to scalar parameters and results (see [ABI.md](ABI.md)).

## Type correspondence

| C | Hakuba |
| --- | --- |
| `char`, `signed char` / `unsigned char` | `i8` / `u8` |
| `short`, `int`, `long` (LP64) | `i16`, `i32`, `i64` |
| `long long` | `i64` |
| `float`, `double` | `f32`, `f64` |
| `T *`, `void *` | `*T`, `*void` |
| `_Bool` | `bool` |
| `struct S` | `struct` with the same fields, always through a pointer |

On Windows `long` is 32 bits; use `i32` there.

## Limits

- rcc does not support inline assembly, `_Complex`, `__int128` or atomics
  builtins, so C code that needs them cannot be linked.
- C code is not executed by the reference interpreter (`--interp`).
- There is no libc in the output unless the linked C code brings its own; the
  `rt_write` / `rt_exit` helpers of every Raicho executable are what `std/io`
  uses.
