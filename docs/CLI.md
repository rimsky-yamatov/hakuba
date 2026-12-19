# Command line reference

```
hakuba build FILE.hkb [options]
hakuba run   FILE.hkb [options] [-- program arguments]
hakuba check FILE.hkb
hakuba version | help
```

## Commands

- **build** compiles the program and its imports. The default output is an
  executable named after the input file; use `--emit` for other formats.
- **run** builds into a temporary file, runs it, forwards the exit status and
  reports death by signal (a trap shows as signal 4). Everything after `--` goes
  to the program. With `--interp` the program runs on the reference interpreter
  instead.
- **check** parses, type-checks, generates IR and verifies it, without writing
  anything.

## Options

| Option | Description |
| --- | --- |
| `-o FILE` | output path (`-` for standard output with `--emit rcht`) |
| `-t TARGET` | `x86_64-linux` (default on x86-64), `aarch64-linux`, `riscv64-linux`, `x86_64-windows`, `x86_64-macos`, `aarch64-macos` and the other triples Raicho knows |
| `-F FORMAT` | executable format `elf`, `pe` or `macho`; chosen from the target by default |
| `--emit KIND` | `exe`, `obj` (relocatable object), `rcht` (IR text), `rchb` (IR binary) |
| `-P PRESET` | optimisation pipeline `O0`, `FAST` or `FULL` (default) |
| `--link FILE` | merge a `.c`, `.rchb` or `.rcht` file into the program; repeatable |
| `--interp` | `run` only: use the checking interpreter |
| `--no-overflow-check` | `+ - *` wrap instead of trapping |
| `--no-bounds-check` | skip index and slice bound checks |
| `--kernel` | freestanding object flags |
| `-g0` | do not emit line tables |
| `--std DIR` | read the standard library from `DIR` |

## Environment

| Variable | Effect |
| --- | --- |
| `HAKUBA_RCC` | path of the rcc executable used for `.c` inputs |
| `HAKUBA_VERBOSE` | print IR verifier warnings (dead code the optimiser removes) |

## Exit status

`hakuba` exits with 1 for a compile error, 2 for bad usage, 3 for an internal
error (the generated IR failed verification — please report it) and otherwise
with the status of the program for `run`.

## Debugging tips

- `hakuba build prog.hkb --emit rcht` prints the IR, with source locations.
- `hakuba run prog.hkb --interp` reports undefined behaviour that a native run
  would silently get away with.
- Traps die with `SIGILL`; compile with `-P O0` and run under a debugger to find
  the failing line (line tables are on by default).
