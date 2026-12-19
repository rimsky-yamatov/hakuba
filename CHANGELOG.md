# Changelog

## 0.1.0

First public version.

- Language: fixed-width integers and floats, pointers, arrays, slices, structs,
  tuples with multiple results, enums, type aliases, methods, function
  pointers, modules, `defer`, `switch`, `for` loops with ranges and element
  iteration, `if` with an init clause, constants, global variables with
  arbitrary initialisers.
- Checked arithmetic by default, with wrapping and saturating operators;
  bounds-checked indexing and slicing.
- Standard library: `io`, `mem`, `str`, `math`, `fmt`, `assert`, `os`.
- Targets: x86-64, AArch64 and RISC-V 64 on Linux, x86-64 on Windows, x86-64
  and AArch64 on macOS.
- C interoperability through rcc (`--link`).
- Reference interpreter mode (`run --interp`).
