# How the compiler works

Hakuba is a single-pass-per-phase compiler written in C11 (about 3,000 lines).
It never produces machine code itself: it builds a Raicho module through the
public builder API (`rch_v1_*`) and lets Raicho verify, optimise and encode it.

```
 source ─▶ lexer ─▶ parser ─▶ AST ─▶ declare ─▶ resolve ─▶ gen ─▶ Raicho IR ─▶ verify ─▶ opt ─▶ target ─▶ exe
          lexer.c   parser.c  hk.h    check.c    check.c   gen.c                 (libraicho)
```

| File | Role |
| --- | --- |
| `src/util.c` | allocation helpers, diagnostics, growable arrays |
| `src/lexer.c` | tokens, literals, automatic semicolons |
| `src/parser.c` | recursive descent parser, precedence climbing for expressions |
| `src/hk.h` | AST, types, symbol tables and every cross-file declaration |
| `src/types.c` | semantic types: interning, C-compatible layout, tuples |
| `src/check.c` | module loading, symbol declaration, type resolution, constant evaluation |
| `src/gen.c` | type checking and IR generation, fused in one walk over the AST |
| `src/main.c` | command line driver: compile, link, emit, run |
| `std/*.hkb` | the standard library, embedded by `tools/embed.c` |

## Phases

1. **Load** (`load_program`). The root file is parsed; each `import` is resolved
   (embedded `std/…` or a path relative to the importing file) and parsed
   recursively. Modules end up in dependency order. Import cycles are detected
   by registering a module before its imports are parsed.
2. **Declare** (`declare_module`). Every top-level name gets a `Sym`. Methods
   are keyed `Type.name`. Nothing is resolved yet, so declaration order does not
   matter.
3. **Resolve.** `sym_type` computes types lazily: struct layouts, enum members,
   constants and function signatures are resolved on first use, with a state
   flag to report definitions that depend on themselves.
4. **Create.** Every function and global gets its IR object up front, so bodies
   can call each other freely.
5. **Generate.** `gen_function` walks each body. There is no separate type
   checking pass: `gen_expr` returns a `Val` carrying its type, and conversions
   are checked where values are consumed (`coerce`).
6. **Verify and compile.** The module goes through Raicho's verifier. A failure
   here is a compiler bug and is reported as an internal error.

## Values

`gen_expr` returns a `Val`:

| Kind | Meaning |
| --- | --- |
| `V_CONST` | a compile-time constant, possibly untyped (`ty_ilit`, `ty_flit`, `ty_nil`) |
| `V_REG` | a scalar in an SSA value |
| `V_MEM` | an aggregate, represented by its address |
| `V_NONE` | no value (a call of a function without a result) |

Untyped constants stay constants until they meet a typed operand; arithmetic on
two constants is folded by the same routines the declaration pass uses
(`const_binary`, `const_unary`, `const_cast`).

## Locals, blocks and reachability

All locals are stack slots and are loaded and stored on each use; Raicho's
`mem2reg` pass promotes them. This keeps the generator simple and avoids
phi-placement logic: block arguments are used only for the join of `&&` / `||`.

Two Raicho rules shape the generator: the entry block cannot be a branch target
(loops get a separate header block), and a block argument is visible only in its
own block (parameters are spilled to slots at function entry, and the result
of a logical operator is copied into a plain value).

Code after `return`, `break` or `continue` is placed in a fresh block that no
branch reaches. Each block counts the branches that target it, so the end of a
function is known to be reachable or not; reaching the end of a non-void
function is a compile error unless the final block is unreachable.

## Checks

`+ - *` use the IR's overflow-reporting operations (`sadd_ovf`, `umul_ovf`, ...)
to compute a flag and branch to a trap block. Index and slice bounds use one
unsigned comparison, which also catches negative indices. Saturating operators
select between the result and the type limit with `select`.

## Defer

Deferred calls are stored as AST expressions. At every exit from a scope
(`return`, `break`, `continue`, the closing brace) the generator re-emits the
pending calls in reverse order. This is why a deferred call is evaluated when
the scope exits rather than when `defer` runs.

## Global initialisers

Scalar constants become IR global initialisers. Anything else is collected and
emitted into the internal function `hk.init`, which `main` of the root module
calls first.

## Adding a feature

A typical change touches `hk.h` (new AST fields), `lexer.c`/`parser.c`
(syntax), `check.c` (declarations and types) and `gen.c` (lowering), plus a
test in `tests/cases` or `tests/bad`. See [CONTRIBUTING.md](../CONTRIBUTING.md).
