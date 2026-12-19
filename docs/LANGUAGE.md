# Hakuba language reference

This document describes the language as implemented by the compiler in this
repository. Examples are small, complete programs unless stated otherwise.

## Source text

Source files are UTF-8 and use the extension `.hkb`. `//` starts a comment that
runs to the end of the line; `/* ... */` comments do not nest.

**Semicolons are inserted automatically**, as in Go: a newline ends a statement
when the last token on the line is an identifier, a literal, `)`, `]`, `}`, or
one of `return`, `break`, `continue`, `true`, `false`, `nil`. Inside
parentheses and braces that hold comma separated lists (arguments, parameters,
literals) a trailing newline before the closing bracket is ignored. An `else`
must start on the same line as the closing brace of the `if` before it, or on
the next line.

Keywords:

```
fn var let const struct enum type if else for in break continue return
extern import defer switch case default as true false nil sizeof alignof
```

### Literals

| Form | Examples |
| --- | --- |
| Integer | `42`, `1_000_000`, `0xff`, `0b1010`, `0o17` |
| Float | `3.14`, `1e9`, `2.5e-3` (a digit must follow the `.`) |
| Character | `'a'`, `'\n'`, `'é'` — an *untyped integer* holding the code point |
| String | `"hello\n"` — a `[]u8` (see below) |
| Boolean | `true`, `false` |
| Pointer | `nil` |

String escapes: `\n \t \r \0 \\ \' \" \a \b \f \v \e \xHH`.

## Types

| Type | Meaning |
| --- | --- |
| `bool` | `true` / `false`, one byte |
| `i8 i16 i32 i64`, `u8 u16 u32 u64` | fixed width integers |
| `isize`, `usize`, `byte` | aliases of `i64`, `u64`, `u8` (all targets are 64-bit) |
| `f32`, `f64` | IEEE 754 floating point |
| `*T` | pointer to `T`; `*void` is an untyped pointer |
| `[N]T` | array of `N` elements; `N` is a constant expression |
| `[]T` | slice: a pointer and a length (`s.ptr`, `s.len`), 16 bytes |
| `(T1, T2, ...)` | tuple of two or more elements, fields `.0`, `.1`, ... |
| `fn(T1, T2) -> R` | function pointer |
| `struct`, `enum`, `type` | user defined, see below |

There are **no implicit conversions** between typed values. The only implicit
conversions are:

- an untyped constant to any type that can hold it (`var b: u8 = 200`);
- `nil` to pointers, function pointers and slices (the empty slice);
- any `*T` to `*void`.

Everything else needs `as`.

### Untyped constants

Integer, character and float literals are *untyped* until they meet a typed
operand: `x + 1` takes the type of `x`; `var y = 1` gives `y` the type `i64`;
`var z = 2.5` gives `f64`. Constant expressions are folded at compile time and
checked for overflow (`var b: u8 = 256` is an error).

### Structs

```
struct Point { x, y: f64 }
struct Particle {
    pos, vel: Point
    alive: bool
}
```

Fields may be grouped (`x, y: f64`) and are separated by newlines, `;` or `,`.
Layout is C compatible: natural alignment and trailing padding. A struct cannot
contain itself by value (use a pointer).

Struct values are built with literals — `Point{ x: 1.0, y: 2.0 }`; omitted
fields are zero — and compared field by field by the programmer, not with `==`.
Assignment, argument passing and returning copy the whole value.

`p.x` works on a struct and on a pointer to a struct (one level of automatic
dereference).

### Enums

```
enum Color { Red, Green, Blue }          // i32 based, 0, 1, 2
enum Level: u8 { Low = 10, High }        // explicit base type; High == 11
```

Members are written `Color.Red` (or `module.Color.Red`). An enum is a distinct
integer type: it converts to and from integers only with `as`, and compares
only with its own members.

### Type aliases

```
type Handler = fn(i64) -> i64
```

An alias is the same type under another name.

### Tuples

```
fn divmod(a: i64, b: i64) -> (i64, i64) {
    return a / b, a % b
}

q, r := divmod(17, 5)        // unpack
a, b = b, a                  // parallel assignment (right side is evaluated first)
t := divmod(9, 2)
use(t.0, t.1)
```

A tuple is an anonymous struct with fields `_0`, `_1`, ...; `_` ignores a value
when unpacking.

## Declarations

### Functions

```
fn add(a: i64, b: i64) -> i64 { return a + b }
fn log(msg: []u8) { ... }            // no result
fn point(x, y: f64) -> Point { ... }  // grouped parameters
```

Parameters are ordinary local variables. Aggregates (structs, arrays, slices,
tuples) are passed by value: the callee gets its own copy.

`main` is the entry point of the root file. It may be declared as `fn main()`,
`fn main() -> i32`, or `fn main(argc: i32, argv: **u8) -> i32`. A `main`
without a result exits with status 0.

### Methods

```
fn (r: *Rect) scale(k: i64) { r.w *= k; r.h *= k }
fn (r: Rect) area() -> i64 { return r.w * r.h }

var r = Rect{ w: 2, h: 3 }
r.scale(2)
n := r.area()
```

A method is a function with an explicit receiver parameter whose type is `T` or
`*T` for a struct type `T` declared in the same module. The call `x.m(...)`
passes the address of `x` (or `x` itself, copied) as the receiver, whichever
the method declares. If the struct has a *field* named `m` holding a function
pointer, `x.m(...)` calls through the field instead.

### Extern functions

```
extern fn rt_write(fd: i64, p: *u8, n: i64) -> i64
extern "c" fn printf_like(fmt: *u8, ...) -> i32
```

An extern function has no body; it is resolved at link time (the Raicho
runtime helpers, or code linked with `--link`). Only scalar parameters and
results are allowed. A trailing `...` declares a C style variadic function;
narrow integer and `f32` arguments are promoted as in C.

### Constants and global variables

```
const N = 64                         // untyped constant
const Mask: u32 = 0xff
var counter: i64                     // zero initialised
var table: [4]i64 = [4]i64{1, 2, 3, 4}
```

`const` needs a value that is evaluable at compile time (arithmetic on other
constants, `sizeof`, enum members, casts) or a string literal (`const name = "hakuba"`, a `[]u8`). Global variables may be initialised
with any expression; scalar constants are placed in the data section, the rest
runs in a start-up function before `main`, in module dependency order. A global
without a constant initialiser needs a type annotation.

### Modules

Every file is a module named after its file. `import "path"` loads another
file relative to the importing file (the `.hkb` extension is optional);
`import "std/name"` loads a standard library module. Members are used with the
module name: `math.max(1, 2)`. `import "x" as y` renames the module locally.
Everything at the top level of a module is public. Import cycles are errors.

## Statements

```
var x: i64             // zero initialised
var y = 10             // inferred
let z = 5              // cannot be assigned to, nor have its address taken
w := 7                 // short for var w = 7
const K = 3            // local constant
```

All variables are zero initialised. Redeclaring a name in the same block is an
error; shadowing in an inner block is fine.

**Assignment:** `=`, and `+= -= *= /= %= &= |= ^= <<= >>=` as well as the
wrapping and saturating forms `+%= -%= *%= +|= -|= *|=`. `_ = f()` evaluates
and discards.

**if:**

```
if x < 0 { ... } else if x == 0 { ... } else { ... }
if v, ok := lookup(k); ok { use(v) }     // with an init statement
```

Conditions must be `bool`.

**for:**

```
for { ... }                           // forever
for x < 10 { ... }                    // while
for i := 0; i < n; i += 1 { ... }     // C style
for i in 0..n { ... }                 // 0, 1, ..., n-1
for i in 1..=n { ... }                // 1, ..., n   (inclusive, safe at the type maximum)
for x in xs { ... }                   // elements of an array or slice (copies)
for i, x in xs { ... }                // index and element
```

The bounds of a range and the collection are evaluated once. The loop variable
is a fresh copy per iteration; assigning to it does not change the loop.

**switch:**

```
switch n {
case 1:        a()
case 2, 3:     b()
default:       c()
}
switch {                 // no tag: the first true case runs
case x < 0: ...
case x > 0: ...
}
```

There is no fall-through. Case values must be distinct constants. `break`
leaves the switch; `continue` refers to the enclosing loop.

**Labels** name a `for` or `switch` so that `break` and `continue` can reach an
outer statement:

```
outer: for i in 0..n {
    for j in 0..n {
        if done(i, j) { break outer }
        if skip(i, j) { continue outer }
    }
}
```

**break / continue / return** behave as usual; `return a, b` returns a tuple.

**defer:**

```
fn work() {
    defer cleanup()
    ...
}
```

A deferred call runs when the enclosing *block* ends, on every path (`return`,
`break`, `continue` and falling off the end), last deferred first. The call —
including its arguments — is evaluated at that moment, not when `defer` is
executed.

## Expressions

Precedence, from lowest to highest:

| Level | Operators |
| --- | --- |
| 1 | `\|\|` |
| 2 | `&&` |
| 3 | `== != < <= > >=` |
| 4 | `+ - \| ^` and the wrapping/saturating forms `+% -% +\| -\|` |
| 5 | `* / % << >> &` and `*% *\|` |
| 6 | `as` (type conversion) |
| unary | `- ! ~ * &` |

`&&` and `||` short-circuit.

### Arithmetic

Operands of a binary operator must have the same type (an untyped constant
adapts). For integers:

| Operator | On overflow |
| --- | --- |
| `+ - *`, unary `-` | **trap** (disable with `--no-overflow-check`) |
| `+% -% *%` | wrap around (two's complement) |
| `+\| -\| *\|` | saturate at the type's minimum / maximum |

Division and remainder by zero, and `MIN / -1`, trap. Shifts take any integer
count; a count that is negative or not smaller than the bit width traps (a
constant count is checked at compile time). `>>` is arithmetic for signed and
logical for unsigned types.

Floats support `+ - * /` and the comparisons; `x != x` is true for NaN.

### Conversions

`e as T` converts between integers (truncate or extend), integers and floats
(float to integer rounds toward zero, saturates at the limits of the target type, and turns NaN into 0), `f32` and `f64`, `bool`
to an integer, pointers (any pointer type to any other), pointers and 64-bit
integers, and function pointers and pointers. There is no integer to `bool`
conversion: write `x != 0`.

### Pointers

`&x` takes an address (of variables, fields and elements, and of struct and
array literals); `*p` dereferences. `p + n` and `p - n` move by `n` elements,
`p - q` counts elements between two pointers of the same type, and `p[i]`
indexes unchecked. Dereferencing `nil` faults at run time.

### Arrays and slices

```
var a: [5]i64
a[2] = 7
s := a[1:4]              // slice of an array, shares memory
t := s[1:]               // slice of a slice
n := len(a)              // 5 (a constant for arrays)
for i := 0; i < s.len; i += 1 { ... }
lit := []i64{1, 2, 3}    // slice over a temporary array
```

Indices and slice bounds are checked (`0 <= lo <= hi <= len`) and trap when
wrong. A string literal has type `[]u8`; `len("abc")` is the constant 3. A slice
literal or a string literal is backed by memory that lives as long as the
enclosing function (string literals are static): do not return a slice literal.

### Built-in functions

| Call | Result |
| --- | --- |
| `len(x)` | length of an array, slice or string literal |
| `slice(p, n)` | the slice of `n` elements starting at pointer `p` |
| `sizeof(T)`, `alignof(T)` | constants |
| `trap()`, `unreachable()` | stop the program |
| `sqrt fabs floor ceil trunc round` | float functions (`round` rounds half to even) |
| `popcount clz ctz bswap` | integer bit functions |

A user function with the same name takes precedence over a built-in.

## Runtime behaviour

- A **trap** stops the program immediately. On Linux the process dies with
  `SIGILL`, so the shell reports exit status 132; `hakuba run` prints a message.
  The trap code identifies the cause (see [ABI.md](ABI.md)).
- Local and global variables start zeroed.
- There is no heap by default; `std/mem` offers a bump allocator.

## Limitations

- No generics, closures, unions, operator overloading or interfaces.
- Methods exist only on structs, and only in the module of the struct.
- Strings are plain byte slices; `==` does not compare them (use `str.eq`).
- Float formatting lives in `std/fmt`; there is no `printf`.
- Program output is not shown by `hakuba run --interp`.
- Targets are 64-bit only.
