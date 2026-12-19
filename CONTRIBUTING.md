# Contributing

Thanks for taking an interest in Hakuba.

## Build and test

```sh
git clone --recursive https://github.com/rimsky-yamatov/hakuba.git
make            # compiler
make rcc        # C front end, needed by the interop tests
make check      # test suite + cross-compilation matrix
HK_INTERP=1 tests/run.sh   # additionally run every test on the reference interpreter
```

## Tests

- `tests/cases/*.hkb` and `examples/*.hkb` are run, and their output compared.
  Header comments describe the expectation:
  `// out: LINE` (repeatable), `// exit: N`, `// args: A B`, `// link: FILE`,
  `// no-interp`.
- `tests/bad/*.hkb` must be rejected; `// error: TEXT` names a substring of the
  expected message.
- `tests/interop/` holds programs linked with C code.
- `tests/targets.sh` compiles the examples for every supported target.

A bug fix should come with a test that fails without it. Programs that read
uninitialised memory or otherwise rely on undefined behaviour are caught by
`HK_INTERP=1`; please run that before sending a change to the code generator.

## Style

- C11, 2 space indentation, no tabs, lines up to about 110 characters.
- Diagnostics use the form `file:line:col: error: message`, start in lower case
  and quote names with single quotes.
- Keep the language small. Before adding a feature, ask whether it can be a
  library function, and write down the lowering in `docs/ABI.md` if it changes
  the ABI.

## Commits

One logical change per commit, with a short imperative subject
(`gen: copy the join block argument into a plain value`). Prefix with the area:
`lexer`, `parser`, `check`, `types`, `gen`, `driver`, `std`, `tests`, `docs`,
`build`.
