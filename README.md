# Hakuba

Hakuba (白馬) is a small, statically typed systems programming language that
compiles through the [Raicho](https://github.com/raicho-ir/raicho) SSA IR.
It has a Go/C flavoured syntax, no garbage collector and no runtime, and it
produces freestanding executables for several platforms from a single compiler
binary.

```
import "std/io"

struct Vec { x, y: f64 }

fn (v: Vec) dot(w: Vec) -> f64 {
    return v.x * w.x + v.y * w.y
}

fn main() {
    a := Vec{ x: 1.0, y: 2.0 }
    io.println_int(a.dot(a) as i64)   // 5
}
```

## Highlights

- **Small and explicit.** Fixed-width integers, explicit casts (`x as u8`), no
  implicit conversions, no hidden allocation.
- **Safe by default, fast on request.** Integer overflow, out-of-range indices,
  bad slice bounds and oversized shifts *trap*; wrapping (`+%`) and saturating
  (`+|`) operators are spelled out. `--no-overflow-check` and
  `--no-bounds-check` remove the checks.
- **Slices, structs, tuples, methods, enums, defer, `for ... in` ranges**,
  function pointers and modules, in a language you can read in an afternoon.
- **Freestanding output.** `hakuba build` writes a static ELF, PE or Mach-O
  executable for x86-64, AArch64 or RISC-V 64 without any external linker or
  libc.
- **Reference interpreter.** `hakuba run --interp` executes the program on
  Raicho's checking interpreter, which detects undefined behaviour such as
  reads of uninitialised memory.
- **C interop through rcc.** `--link file.c` compiles C with
  [rcc](https://github.com/raicho-ir/rcc) and links it into your program at the
  IR level.

## Getting started

```sh
git clone --recursive https://github.com/rimsky-yamatov/hakuba.git
cd hakuba
make            # builds build/hakuba (and libraicho from the submodule)
make rcc        # optional: the C front end used by --link
make check      # runs the test suite and the cross-compilation matrix

build/hakuba run examples/hello.hkb
build/hakuba build examples/sort.hkb -o sort && ./sort
build/hakuba build examples/hello.hkb -t aarch64-linux -o hello-arm64
```

Requirements: a C11 compiler and `make`. Nothing else is needed to build or run;
the standard library is embedded in the compiler.

## Command line

```
hakuba build FILE.hkb [options]   compile to an executable (default), object or IR
hakuba run   FILE.hkb [options]   build, then run the program (-- passes arguments)
hakuba check FILE.hkb             type-check and verify only
```

| Option | Meaning |
| --- | --- |
| `-o FILE` | output file |
| `-t TARGET` | `x86_64-linux`, `aarch64-linux`, `riscv64-linux`, `x86_64-windows`, `x86_64-macos`, `aarch64-macos` |
| `--emit KIND` | `exe` (default), `obj`, `rcht` (IR text), `rchb` (IR binary) |
| `-P PRESET` | optimisation pipeline: `O0`, `FAST`, `FULL` |
| `--interp` | run on the reference interpreter (no program output) |
| `--link FILE` | link a `.c`, `.rchb` or `.rcht` file |
| `--no-overflow-check`, `--no-bounds-check` | drop the runtime checks |
| `--kernel`, `-g0` | freestanding object flags / no line tables |

More in [docs/CLI.md](docs/CLI.md).

## Documentation

- [Language reference](docs/LANGUAGE.md)
- [Standard library](docs/STDLIB.md)
- [ABI and lowering](docs/ABI.md)
- [C interoperability](docs/INTEROP.md)
- [How the compiler works](docs/INTERNALS.md)
- [Contributing](CONTRIBUTING.md) · [Changelog](CHANGELOG.md)

## Status

Hakuba is young. The language is small on purpose and parts of it will still
change before 1.0. Known limitations are listed in the
[language reference](docs/LANGUAGE.md#limitations): no generics, no closures,
no unions, global initialisers run at start-up, and the interpreter cannot show
program output.

## License

Dual-licensed under [Apache-2.0](LICENSE-APACHE) or [MIT](LICENSE-MIT), at your
option. Raicho and rcc are included as submodules under their own licences.
