# Swan Language Learning Guide

> **Repository guide for the language and compiler as implemented in this repository.**
> This document distinguishes syntax accepted by the lexer/parser from features that
> are semantically checked, lowered, or executable. A parsed construct is not
> automatically a fully implemented runtime feature.

## 1. What Swan is

Swan is a statically typed, indentation-based programming language. Source files use
the `.swan` extension. Indentation delimits blocks; Swan does not use braces, colon
block markers, or `end` terminators.

The compiler is implemented in C++17. Its frontend and middle-end are Swan-specific.
The native backend uses LLVM APIs for LLVM IR construction, optimization, and target
code generation, with a linker/runtime integration for native output.

### Design characteristics

- **Indentation-based syntax:** indentation is structural, not decorative.
- **Static types:** declarations may state a type or infer it from an initializer.
- **Explicit binding mutability:** `let`, `var`, and `const` have different rules.
- **Structured control flow:** functions, branches, loops, matches, and returns.
- **Generic functions and declarations:** generic parameters can carry trait constraints.
- **Compiler-managed memory:** CMM plans storage and lifetime operations; user code is
  not intended to manually allocate or free memory.
- **LLVM native compilation:** Swan source is not intended to be translated to C and
  compiled by a C compiler.

## 2. First program

Create `hello.swan`:

```swan
fn main()
    let message str = "Hello, Swan!"
    print(message)
```

Compile/check it with the compiler:

```sh
swanc hello.swan
```

With no output option, `swanc` validates the compilation pipeline. To request a
native executable:

```sh
swanc hello.swan -o hello
./hello
```

The executable output path activates native output mode. The exact availability of
native output depends on the backend, target toolchain, and runtime being built and
installed correctly.

## 3. Formatting and lexical rules

### Indentation

- Use consistent indentation. Four spaces per level is a practical convention.
- A nested block is indented beneath its owning declaration or control statement.
- The lexer emits `Indent` and `Dedent` tokens to represent block boundaries.
- Mixed tabs and spaces on a non-blank line are diagnosed.
- Blank lines and comment-only lines do not create blocks.
- Newlines inside parentheses and square brackets may be continued without ending
  the surrounding expression.

Correct:

```swan
fn greet(name str)
    if name != ""
        print("Hello, " + name)
    else
        print("Hello")
```

Incorrect Swan-style block syntax:

```text
fn greet(name: str) {
    print(name)
}
```

Swan does not use C/Java-style braces or colon-separated type annotations.

### Comments

The lexer supports line comments beginning with `#` or `//`, and nested block
comments using `/* ... */`.

```swan
# A line comment
// Also a line comment

/*
   A block comment.
   Block comments may nest.
*/
fn main()
    pass
```

A hash followed by a quote can begin a raw string, so not every `#` is a comment
marker.

### Identifiers and source text

Identifiers may contain Unicode characters. The lexer validates UTF-8 and records
source locations. Token offsets are zero-based UTF-8 byte offsets; line and column
numbers are one-based.

## 4. Keywords and reserved words

The lexer recognizes the following vocabulary. Recognition by the lexer does not
guarantee that every word has complete semantic or backend support.

### Core declarations and functions

| Keyword | Purpose |
|---|---|
| `fn` | Function declaration |
| `fn-thread`, `thread_fn` | Thread-function spelling |
| `let` | Immutable binding |
| `var` | Mutable binding |
| `const` | Compile-time constant binding |
| `extern` | External function declaration |
| `struct` | Structure declaration |
| `enum` | Enumeration declaration |
| `type` | Type alias declaration |
| `trait`, `impl` | Trait and implementation vocabulary |
| `operator` | Operator declaration |
| `namespace` | Namespace declaration |
| `export` | Export declaration |
| `import` | Module import |
| `public`, `internal`, `protected`, `private` | Visibility modifiers |

### Control flow

| Keyword | Purpose |
|---|---|
| `if`, `else` | Conditional branching |
| `guard` | Guard with an exit/else block |
| `while` | Conditional loop |
| `for`, `in` | Collection/range iteration |
| `upto` | Upper-bound range iteration |
| `loop` | Unconditional loop |
| `match`, `case` | Pattern matching |
| `switch` | Match-style alias in the parser |
| `return` | Return from a function |
| `break`, `continue` | Loop control |
| `block` | Explicit nested block |
| `then` | Sequential statement prefix or post-`while` block |
| `pass` | Empty statement |
| `try`, `catch` | Exception-handling syntax |
| `throw`, `rethrow` | Exception propagation vocabulary |

### Values, types, and modifiers

| Keyword | Purpose |
|---|---|
| `true`, `false` | Boolean literals |
| `none`, `?` | Lexically map to the false Boolean token |
| `null` | Distinct null literal |
| `self` | Receiver/self reference |
| `from` | Declaration/import grammar vocabulary |
| `as`, `is` | Cast/type-constraint vocabulary |
| `async`, `await` | Asynchronous function vocabulary |
| `static`, `inline`, `final` | Declaration modifiers |
| `pre`, `post` | Pre/post modifier vocabulary |
| `init` | Initialization method vocabulary |
| `requires`, `ensures` | Function precondition and postcondition clauses |
| `root`, `class`, `union` | Aggregate/type vocabulary |
| `bool`, `int`, `float` | Built-in type spellings |
| `not` | Logical negation spelling |

The lexer also reserves `await`, `async`, `root`, `class`, `case`, `as`,
`is`, `pass`, `try`, `trait`, `impl`, `init`, `throw`, `rethrow`,
`catch`, `then`, `requires`, `ensures`, visibility words, primitive type words,
and several modifier words as reserved tokens. Some are parsed and represented in the AST while their
full semantic or backend behavior remains incomplete.

**Not keywords:** `alloc`, `new`, `deinit`, and similar allocator/lifetime names
are ordinary identifiers at the lexical level. The semantic phase explicitly
rejects prohibited manual allocation/deallocation and lifetime-hook operations.

## 5. Variables, constants, and types

### Bindings

```swan
let language str = "Swan"  # immutable
var count int = 0          # mutable
const max_items int = 100  # compile-time constant
```

Rules:

- A binding requires an initializer.
- `let` cannot be reassigned.
- `var` can be reassigned.
- `const` is immutable and must satisfy compile-time constant restrictions.
- An omitted type annotation is inferred from the initializer when supported.

```swan
let inferred = 42
var total int = inferred
total += 8
```

### Built-in type spellings

The semantic and IR layers normalize aliases. Common spellings include:

| Concept | Accepted spellings / aliases |
|---|---|
| Integer | `int`, `Int`, `Integer`, `i64` (default signed 64-bit) |
| Narrow signed integer | `i8`, `i16`, `i32` |
| Unsigned integer | `u8`, `u16`, `u32`, `u64` |
| Floating point | `float`, `Float`, `Double`, `f64` (default 64-bit) |
| Single precision | `f32` |
| Boolean | `bool`, `Bool`, `Boolean` |
| String | `str`, `Str`, `string`, `String` |
| No return value | `void`, `Void` |
| Null | `null`, `Null` |

Explicit-width scalar names are recognized by semantic analysis and retained in
function signatures and IR. The LLVM backend lowers them to the corresponding
integer or floating-point width; unsigned integer division, remainder, ordering,
and right shift use unsigned LLVM operations. The C backend uses matching
fixed-width C integer types and unsigned-safe formatting for unsigned output.
The common `int`/ `Int` and `float`/ `Float` spellings remain 64-bit defaults.

**Current limitation:** do not assume that an unsuffixed integer literal is
contextually narrowed to an explicitly narrower integer type. Width-sensitive
literal initialization and conversion rules still require additional work.

Fixed-width signatures can be declared directly:

```swan
fn signedByte(value i8) -> i8
    return value

fn unsignedCount(value u32) -> u32
    return value

fn singlePrecision(value f32) -> f32
    return value

fn addCounts(left u32, right u32) -> u32
    return left + right
```

Use matching widths at call sites, across assignments, and for arithmetic operands.
The semantic checker rejects mixed scalar widths and signed/unsigned integer
arithmetic rather than silently choosing a default type. Implicit narrowing is not a general-
purpose conversion mechanism.

### Arrays, tuples, tasks, and function types

The parser supports array and tuple literals, array type suffixes, nested generic
type syntax, and function/lambda syntax. The IR recognizes forms such as
`Array<T>`, `Task<T>`, and `Function<...>`.

```swan
let values Array<Int> = [2, 4, 6]
let pair = (10, "ten")
```

Type syntax is whitespace-separated in declarations:

```swan
let score int = 99
fn square(value int) -> int
    return value * value
```

There is no colon between a variable name and its type.

## 6. Functions and calls

```swan
fn add(left int, right int) -> int
    return left + right

fn main()
    let result = add(20, 22)
    print(result)
```

Rules and supported syntax:

- Parameters use `name Type`.
- Return types follow `-> Type`.
- Functions without an explicit return annotation use the parser's inferred/default
  function return handling; use explicit return types for public interfaces.
- Default parameter expressions are parsed and checked. Required parameters cannot
  follow defaulted parameters.
- Trailing commas are accepted in parameter and call lists.
- `extern fn` declarations are parsed for external functions.
- Operator declarations have dedicated parser syntax.
- `async fn` and thread-function modifiers are represented in function metadata;
  runtime completeness depends on later compiler stages.

Example with a default argument:

```swan
fn greet(name str, punctuation str = "!")
    print("Hello, " + name + punctuation)
```

### Preconditions and postconditions

Function contracts are written at the beginning of a function body. Every
`requires` condition is checked before the function's statements run. Every
`ensures` condition is checked immediately before each return; within an
`ensures` expression, `result` refers to the value being returned.

```swan
fn bounded(value int, upper int) -> int
    requires value <= upper
    ensures result == upper
    return upper
```

A failed contract calls the runtime `abort` builtin with a contract-violation
message. Put all `requires` clauses before all `ensures` clauses. Contracts
belong at the start of the function body, before ordinary statements.

### Operators

The lexer tokenizes the following operator families. The expression parser consumes
expression operators; arrows and range markers are also used by declaration and
control-flow grammar:

| Family | Operators |
|---|---|
| Assignment | `=`, `+=`, `-=`, `*=`, `/=`, `%=`, `**=`, `&=`, `|=`, `^=`, `<<=`, `>>=`, `>>>=`, `??=` |
| Arithmetic | `+`, `-`, `*`, `/`, `%`, `**`, `++`, `--` |
| Comparison and membership | `==`, `!=`, `<`, `<=`, `>`, `>=`, `<=>`, `in`, `is`, `as` |
| Logical | `!`, `not`, `&&`, `and`, `||`, `or`, `^^` |
| Bitwise and shifts | `~`, `&`, `|`, `^`, `<<`, `>>`, `>>>` |
| Null-coalescing and optional access | `??`, `??=`, `?.`, `?[` |
| Ranges and structural operators | `..`, `..=`, `..<`, `...`, `.*`, `->`, `->*`, `=>` |

The lexer uses longest-match recognition for overlapping spellings such as
`>=`/`>`, `>>>=`/`>>>`, and `**=`/`**`. The spellings `//`
and `#` begin line comments; `//` is therefore not an integer-division
operator in source code. Operator tokenization and expression support are tested
separately from the semantic/backend support of each operator.

### Sequential `then` statements

Prefix a statement with `then` to make the sequential continuation explicit.
A bare binding after `then` is treated as a `let` declaration.

```swan
fn main()
    then answer = bounded(4, 9)
    then print(answer)
```

## 7. Branches, loops, and ranges

### Conditional branches

```swan
if score >= 90
    print("excellent")
else if score >= 60
    print("pass")
else
    print("retry")
```

Conditions for `if`, `while`, and `guard` are checked as Boolean expressions.

### Guard

```swan
fn require_name(name str) -> bool
    guard name != ""
        else
            return false
    return true
```

The supported semantic analysis requires a guard else block that exits the current
path (currently modeled through return in the guard analysis).

### Post-loop `then` block

A `then` block after a `while` body runs once when that loop exits. It is
outside the loop body and can use bindings from the surrounding function scope.

```swan
fn count(limit int) -> int
    var current int = 0
    while current < limit
        current += 1
    then
        print("Loop ended at:", current)
    return current
```

### Loops

```swan
fn sum_to(limit int) -> int
    var total int = 0
    for index in 0 upto limit
        total += index

    var n int = 0
    while n < limit
        n += 1

    return total
```

The parser supports `for ... in ...`, `for ... upto ...`, `while`, and
unconditional `loop`. `break` and `continue` are validated against loop context.
String iteration is represented in the current semantic element-type model; support
for other iterable types depends on the implementation of the relevant lowering path.

## 8. Structures, enums, aliases, and patterns

### Structures

```swan
struct Point
    x int
    y int

fn origin() -> Point
    return Point(0, 0)
```

The semantic analyzer records aggregate fields and validates positional construction
and field access for supported cases.

### Enums

```swan
enum Direction
    North
    South
    East
    West
```

Enum variants may also declare payloads in parser syntax. Payload and aggregate
lowering must be checked against the current backend support before relying on a
particular representation.

### Type aliases

```swan
type UserId = int
```

Aliases are resolved during semantic compatibility checks. Cyclic aliases are
diagnosed.

### Match

```swan
fn describe(enabled bool)
    match enabled
        case true
            print("enabled")
        case false
            print("disabled")
```

The parser supports guarded match arms and wildcard patterns (`_`). Semantic
analysis checks Boolean and enum exhaustiveness, duplicate/unreachable arms, and
pattern compatibility for implemented cases. `switch` is parsed as a match alias.

## 9. Generics and traits

Generic function, struct, and enum declarations are represented in the AST.
Generic parameters may carry one or more constraints joined with `&`.

```swan
fn identity<T>(value T) -> T
    return value

fn compare<T is Comparable & Equatable>(left T, right T) -> bool
    return left == right
```

The parser preserves generic constraints. The compiler performs generic function
type inference/specialization and trait-constraint validation for supported
conformances.

**Current boundary:** trait resolution implements built-in primitive/composite
conformances and basic user-defined trait/implementation contract validation.
Required method names, arity, parameter and return type spellings, duplicate
implementations, and unknown targets are checked. Trait method dispatch, associated
types, default methods, generic/blanket implementations, and full orphan/coherence
rules are not implemented. Generic type declaration instantiation is more limited
than generic function specialization.

## 10. Modules, imports, namespaces, and exports

Imports use dotted module names or path-like module names:

```swan
import std
import math
```

The compiler searches the source file's directory, configured module search paths,
and configured standard-library locations. For a module name such as `math`, it
looks for `math.swan`, `math/mod.swan`, or `math/main.swan` under those roots.
Dotted names map to directory separators.

The compiler resolves the dependency graph and combines imported declarations under
namespace nodes. Namespace declarations and qualified references are represented
in semantic analysis. Cross-file module loading exists in the compiler driver, but
all import/export and namespace code-generation cases should still be validated
against the target being used.

`export` declarations identify module-level exports. Aliases on imports are
represented in the AST.

## 11. Macros

Swan has a token-based function-like macro expander. Definitions are collected at
module scope and removed before parsing. Parameters use a dollar prefix and
invocations use `name!(...)`.

```swan
macro twice($value)
    $value + $value

fn main()
    let answer = twice!(21)
    print(answer)
```

Macro arguments are collected as balanced token trees and substituted into the
macro body. Expansion has recursion/output limits and source-located diagnostics.
This is token substitution, **not hygienic macro expansion**: generated identifiers
are not automatically renamed to avoid capture. Avoid macros that depend on
accidental caller-scope name interactions.

## 12. Operators and expression precedence

The lexer recognizes arithmetic, assignment, comparison, logical, bitwise, shift,
range, member, optional-access, and custom-operator tokens. The parser's precedence
layers, from lowest to highest, are:

1. Assignment (right associative)
2. Null coalescing (right associative)
3. Logical OR
4. Logical XOR
5. Logical AND
6. Bitwise OR
7. Bitwise XOR
8. Bitwise AND
9. Equality (`==`, `!=`)
10. Comparison, membership, ranges, and type tests/casts
11. Shifts
12. Addition and subtraction
13. Multiplication, division, remainder, and integer division
14. Prefix unary operators
15. Exponentiation (right associative)
16. Calls, member access, indexing, and postfix operators

Exponentiation binds more tightly than a leading unary sign:
`-2 ** 3` is parsed as `-(2 ** 3)`.

Common examples:

```swan
let arithmetic = 2 + 3 * 4
let power = 2 ** 8
let is_valid = arithmetic >= 10 && power == 256
var count = 5
count += 1
```

The parser also recognizes optional member access (`?.`), optional indexing
(`?[...]`), null-coalescing (`??`), ranges, and compound assignment forms.
Some optional/nullability operations are explicitly rejected by semantic analysis
because payload-aware optional types and null-flow analysis are not complete.
Likewise, parsing an operator is not proof that every operator has valid lowering
for every operand type.

## 13. Memory model: CMM

CMM means **Compiler Memory Management**. The language design does not expose
manual allocator/deallocator operations such as `new`, `malloc`, `free`, or
`delete`. The compiler analyzes value use, escape behavior, storage duration,
and lifetime requirements, then creates a storage plan and inserts internal
lifetime operations where needed.

The current CMM pipeline has ownership, lifetime, escape, borrow,
initialization, and aggregate-layout analysis; register, stack, heap, and
async-frame planning; verification; and MIR-driven lowering of internal
operations. Stack and async-frame slots can be reused when their proven
live-block sets are disjoint. The allocator is deliberately conservative:
unknown/empty liveness and any shared live block prevent slot reuse. CMM records
frame sizes and retain/release/destroy operations. Repeated writes to symbol-backed
storage and exact aggregate/index projections are analyzed across reachable CFG
edges. A previous owner is released at a join only when every incoming path
proves the same stored value; missing or conflicting path facts remain unknown.
Calls, task resumes, iterator-protocol operations, unknown pointer stores, and
potentially aliasing projection writes invalidate stale storage facts. The runtime contains support routines for
managed arrays, iterators, tasks, enums, and allocation headers.

Do not interpret the language-level prohibition on manual memory management as a
claim that the implementation never allocates memory internally. Compiler/runtime
implementation allocations are distinct from source-level allocator APIs. The
backend must preserve the compiler's CMM lifetime plan and must not silently invent
an unsafe storage lifetime.

## 14. Compiler architecture and pipeline

### High-level flow

```text
.swan source
  -> Lexer
  -> Macro expansion
  -> Parser / AST
  -> Module resolution
  -> HIR lowering + verification
  -> Semantic analysis / symbol and type model
  -> Trait resolution
  -> THIR lowering + verification
  -> Swan IR generation
  -> Generic function monomorphization
  -> SIL generation + verification + optimization
  -> Swan IR verification + optimization
  -> MIR construction + verification + optimization
  -> CMM analysis / storage planning / verification / lowering
  -> LLVM IR lowering + verification
  -> LLVM optimization + target code generation
  -> object emission
  -> linker + Swan runtime
  -> final executable
```

### What each layer does

| Layer | Responsibility |
|---|---|
| Lexer | Converts source characters into tokens with locations; handles indentation, literals, comments, and lexical diagnostics. |
| Macro expansion | Expands token macros before parsing. |
| Parser / AST | Builds structured declarations, statements, expressions, and source locations. |
| Module resolver | Loads imports, resolves module dependencies, and reports missing/cyclic or invalid module relationships. |
| HIR | Preserves source-oriented structure in a compiler-owned intermediate representation; verifies structural invariants. |
| Semantic analysis | Creates scopes and symbols, resolves names, checks types, calls, declarations, and control-flow rules. |
| Trait resolution | Checks generic substitutions against supported trait conformances and implementation contracts. |
| THIR | Attaches semantic types, resolved symbol identities, and function parameter symbol IDs to HIR nodes. |
| Swan IR | Represents functions, values, instructions, and control-flow blocks for compiler transformations. |
| Monomorphization | Clones generic functions for concrete type substitutions and rewrites generic calls. |
| SIL | A higher-level SSA-like IR with explicit control flow; current executable instructions/CFG are lowered from Swan IR, while the THIR-aware entry point validates typed function declarations and signatures before lowering. It has verification and optimization passes. |
| MIR | A lower-level representation with locals, basic blocks, statements, and terminators, suitable for storage analysis. |
| CMM | Computes storage/lifetime facts, builds and verifies plans, then lowers internal retain/release/destroy operations. |
| LLVM backend | Converts compiler IR/semantic information into verified LLVM IR, optimizes it, and emits target objects. |
| Linker/emitter | Produces the requested artifact, links runtime/platform dependencies, and owns final output handling. |

### Implemented integration versus target backend

The production `Compiler::compile` path currently invokes the frontend and middle-end
through CMM: lexing, macro expansion, parsing, module resolution, HIR, semantic
analysis, trait resolution, THIR, Swan IR, monomorphization, SIL, Swan IR
optimization, MIR, MIR optimization, and CMM planning/lowering.

The current SIL generator is not yet a standalone THIR-to-SIL lowering:
THIR does not contain executable basic blocks. The typed overload validates the
THIR/HIR node sequence, resolves each defined IR function to its typed THIR
declaration, and checks return types, parameter-symbol order, and available
resolved parameter types before the existing IR-to-SIL CFG lowering. A future
THIR-native generator requires THIR to own executable control-flow and
instruction bodies; this is not claimed as complete.

The LLVM/object/linker path is implemented behind the `swanc` native-output
driver. Treat a backend capability as supported only when its target-specific
integration tests and the corresponding CI jobs pass. The pipeline is evolving:
the target stage allocation is 250 optimization passes, but that allocation is
not a claim that all 250 are implemented or scheduled today. Existing passes are
preserved; compatible overflow may move to a later stage only when its
representation and semantic preconditions are satisfied. Do not assume the
presence of a stage name or allocation means the stage is production-complete.

### Current HIR optimization passes

The HIR optimizer currently performs six structural/source-level transformations:
1. Remove redundant grouping nodes and compact/remap the HIR arena.
2. Fold representable signed 64-bit integer unary and binary constant expressions,
   preserving expressions that overflow, divide by zero, or use overloaded operators.
3. Fold literal signed-64-bit integer comparisons (`==`, `!=`, `<`, `<=`, `>`, `>=`)
   when the corresponding operator is not overloaded.
4. Fold fully literal built-in Boolean unary/binary expressions; an operator
   overload declaration disables folding for that operator at this pre-semantic stage.
5. Select the reachable arm of structurally ordinary literal-Boolean `if` statements.
6. Eliminate structurally ordinary `while false` loops, including their unreachable
   bodies. Loops with additional expression/pattern edges are left unchanged.

Integer comparison and Boolean folding run before constant control-flow
pruning, so a literal comparison or Boolean expression can make an `if` or
`while` eligible in the same optimizer invocation.
These are implemented passes, not the 20-pass HIR target allocation.

### Current SIL optimization behavior

SIL optimization currently removes unreachable blocks, folds supported constant
integer/Boolean expressions, folds constant branches, repairs and simplifies
PHI inputs after CFG changes, removes dead pure instructions, and performs
block-local SSA common-subexpression elimination. CSE is restricted to
side-effect-free, non-trapping instructions and rewrites downstream SSA uses
(including uses in successor blocks); it does not perform cross-block value
numbering. Its integer
identity pass handles additive zero, multiplicative zero/one, subtractive zero,
division by one, modulo one, and integer self-comparisons. It preserves
floating-point self-comparisons to retain IEEE NaN behavior and skips binary
operations carrying a resolved operator symbol.

### Current MIR optimization behavior

The MIR optimizer performs iterative constant propagation and folding, including
forward propagation across CFG edges. At control-flow joins it preserves a
constant only when every reachable predecessor supplies the same value; a
conflicting or overwritten value becomes overdefined. It then folds eligible
Boolean branches, removes unreachable blocks, and eliminates dead assignments.
Potentially trapping and side-effecting operations are not discarded by these
transformations. Cross-block propagation is covered by equal-value and
conflicting-predecessor diamond tests.

### Current Swan IR optimization passes

The Swan IR optimizer executes seven passes per non-external function at Basic
level and adds an eighth CFG pass at Aggressive level:

1. Constant-expression folding.
2. Integer identity simplification.
3. Boolean identity simplification and constant Boolean folding.
4. Constant-branch folding.
5. Unreachable-block elimination.
6. Block-local common-subexpression elimination for exact SSA constants,
   function references, unary operations, and binary operations. It rewrites
   uses in successor blocks without assuming cross-block dominance.
7. Dead pure-instruction elimination.
8. At Aggressive level, merge linear basic blocks whose successor has exactly
   one predecessor. The merge preserves instruction order and refuses conditional
   edges, entry-block removal, and multi-predecessor join blocks.

The integer identity pass also folds reflexive comparisons on integer-typed
SSA values (`x == x`, `x != x`, and ordered comparisons) to their exact Boolean
results. The Boolean pass is restricted to Boolean-typed operands. It handles
identity and absorbing values for `&&`/`||`, and Boolean self-equality/inequality.
All IR unary/binary folding and identity passes skip instructions with a resolved
operator symbol, preserving user-defined overload semantics. The optimizer also
does not fold floating-point self-comparisons because IEEE NaN semantics make
`x == x` false for NaN. The None optimization level skips transformation passes.
The pass count is per visited function, not a count of all optimization passes
implemented across every compiler stage.

## 15. Command-line reference

The current `swanc` driver accepts:

| Option | Meaning |
|---|---|
| `-h`, `--help` | Print help |
| `--version` | Print compiler version |
| `-O0` through `-O3` | Select optimization level |
| `-c`, `--emit-object` | Emit a native object file |
| `--emit-llvm` | Emit textual LLVM IR |
| `-o PATH` | Set output path; with no other output mode this requests an executable |
| `--target TRIPLE` | Select LLVM target triple |
| `--cpu NAME` | Select target CPU |
| `-I DIR` | Add a module search directory |
| `--module-path DIR` | Add a module search directory |

Examples:

```sh
# Validate the compilation pipeline
swanc main.swan

# Emit LLVM IR
swanc --emit-llvm main.swan -o main.ll

# Emit an object file
swanc -c main.swan -o main.o

# Build an executable with a chosen optimization level
swanc -O2 main.swan -o main

# Add a module search path
swanc -I ./src main.swan -o app
```

The CLI currently requires exactly one source file for native output modes. Multiple
source arguments are accepted in check/validation mode. The `-O0` to `-O3` values
are accepted by the driver; the Swan IR optimizer currently groups levels into
none/basic/aggressive behavior, while LLVM optimization policy is controlled in the
backend.

## 16. Building Swan from source

Typical CMake build:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The repository requires a C++17 host compiler, CMake, LLVM development headers and
libraries, and the required linker/runtime dependencies. Exact LLVM package names
and supported versions vary by platform and CI image.

Useful targets include:

- `swanc`: Swan compiler driver.
- `swan-lex`: lexer command-line tool.
- `swanc_lexer_tests`, `swanc_parser_smoke`, `swanc_semantic_tests`,
  `swanc_compiler_tests`, and other CTest targets: component/integration tests.

## 17. Diagnostics and debugging workflow

Compiler diagnostics include a stage name and source location, for example:

```text
main.swan:4:9: error: [semantic analysis]: ...
```

Debug in pipeline order:

1. If the token stream is wrong, isolate the lexer.
2. If indentation or grammar is rejected, isolate the parser.
3. If a name, type, call, or control-flow rule fails, inspect semantic analysis.
4. If generic constraints fail, inspect trait resolution and monomorphization.
5. If the frontend succeeds but an IR verifier fails, inspect the named IR stage.
6. If CMM rejects a program, inspect lifetime/escape facts and its storage plan.
7. If LLVM IR or native output fails, inspect backend lowering, target configuration,
   object emission, and linker diagnostics.

Do not work around a semantic or verifier error by skipping the pass. A verifier
failure indicates that the contract between compiler stages was violated.

## 18. Feature maturity and known boundaries

The repository is actively evolving. The following distinctions are important:

- **Parser support:** syntax is recognized and preserved in the AST.
- **Semantic support:** names, types, constraints, and control flow are validated.
- **IR support:** a construct is lowered into the relevant intermediate form.
- **Backend support:** it becomes valid LLVM IR and target code.
- **Runtime support:** generated code executes with the required ABI and runtime behavior.
- **Production support:** regression tests exercise the complete path and expected behavior.

Known boundaries documented in the repository include:

- Trait method dispatch, associated types, default methods, generic/blanket
  implementations, and full coherence/orphan checking.
- Generic aggregate/type instantiation beyond the implemented function specialization.
- Closure capture/escape analysis and complete lambda lowering.
- Full optional-value representation and null-flow analysis; optional access forms
  are parsed but rejected in semantic analysis.
- Complete exception semantics and exception ABI/runtime behavior.
- Some destructuring, modifier, visibility, namespace, and module code-generation paths.
- Backend parity across targets and all language constructs.

Consult `PARSER.md`, `SEMANTIC.md`, `docs/COMPILER_PIPELINE.md`, and
`docs/LLVM_BACKEND_DESIGN.md` for stage-specific implementation contracts. When
documentation and executable tests disagree, treat the current source and tests as
the authority and update this guide with the discovered behavior.

## 19. Suggested learning path

1. Write small functions and immutable/mutable bindings.
2. Practice explicit types, inferred types, arrays, tuples, and aggregate declarations.
3. Add branches, loops, returns, and exhaustive Boolean/enum matches.
4. Read the lexer and parser guides, then inspect the AST definitions.
5. Study semantic symbols, resolved references, and expression type records.
6. Trace one simple function through HIR, THIR, Swan IR, SIL, MIR, and CMM.
7. Read the LLVM backend design and follow an executable compilation test.
8. Add generics/macros/modules only after understanding the diagnostics and current
   implementation limits.

## 20. Source references

- [README](../README.md)
- [Lexer reference](../LEXER.md)
- [Parser reference](../PARSER.md)
- [Semantic analysis reference](../SEMANTIC.md)
- [Compiler pipeline](COMPILER_PIPELINE.md)
- [LLVM backend design](LLVM_BACKEND_DESIGN.md)
- [IR design](IR.md)
- [Lexer implementation](../src/Lexer.cpp)
- [Parser implementation](../src/Parser.cpp)
- [AST definitions](../include/swanc/parser/AST.hpp)
- [Compiler orchestration](../src/Compiler.cpp)
- [Swan IR](../src/IR.cpp)
- [SIL](../src/SIL.cpp)
- [MIR](../src/MIR.cpp)
- [CMM analysis](../src/CMMAnalysis.cpp)
- [CMM lowering](../src/CMMOperations.cpp)
- [LLVM IR lowering](../src/LLVMIR.cpp)
- [LLVM backend](../src/LLVMBackend.cpp)
- [Linker](../src/Linker.cpp)
- [Runtime](../runtime/Runtime.cpp)

---

## 21. Standard-library catalog

This section documents the Swan modules currently checked into \`stdlib/\`. It is an inventory of actual library source, not a roadmap. A function being present in source does not by itself guarantee every target/backend supports it; compile and test against the target runtime you use.

### 21.1 Available modules

| Module | Import | Purpose | Status |
|---|---|---|---|
| \`std\` | \`import std\` | Printing/logging/assertions, integer sorting and binary search | Available in source |
| \`math\` | \`import math\` | Integer and floating-point helper functions | Available in source |
| \`swanui\` | \`import swanui\` | Native view tree, layout, controls, input, state, accessibility and scalar animation | Available; hosted native runtime required |

The current \`stdlib/\` directory does not contain importable modules named \`io\`, \`fs\`, \`net\`, \`thread\`, \`process\`, \`graphics\`, \`window\`, \`json\`, or \`collections\`. Do not assume these imports exist. The compiler/runtime may expose built-ins separately, but they are not modules in this library directory.

### 21.2 \`std\`

Import:

~~~swan
import std
~~~

Top-level functions:

| Function | Signature | Description |
|---|---|---|
| \`println\` | \`println(value String)\` | Print a string and newline. |
| \`debug\` | \`debug(value String)\` | Send a string to the runtime log. |
| \`assert\` | \`assert(condition Bool)\` | Abort if the condition is false. |
| \`panic\` | \`panic(message String)\` | Abort with a message. |

Sorting and searching are namespaces inside \`std\`, not separate modules. All sort functions accept \`Array<Int>\`, mutate it in place, sort ascending, and return \`Void\`.

| Call | Algorithm | Notes |
|---|---|---|
| \`std.sort.auto(a)\` | Adaptive | Insertion sort for arrays of 16 or fewer elements; heapsort otherwise. |
| \`std.sort.heap(a)\` | Heapsort | O(n log n) worst case, O(1) auxiliary storage. |
| \`std.sort.quick(a)\` | Quicksort | Average O(n log n), worst O(n²); smaller-side recursion limits stack depth. |
| \`std.sort.insertion(a)\` | Insertion sort | O(n²); useful for small/nearly sorted input. |
| \`std.sort.bubble(a)\` | Bubble sort | O(n²), exits early if no swaps occur. |
| \`std.sort.selection(a)\` | Selection sort | O(n²). |
| \`std.sort.comb(a)\` | Comb sort | Gap-based comparison sort; O(n²) worst case. |
| \`std.sort.shell(a)\` | Insertion-sort fallback | Currently delegates to insertion sort until the gap-based implementation is revalidated. |
| \`std.sort.merge(a)\` | Stable bottom-up merge sort | O(n²) worst case; in-place insertion merge uses O(1) auxiliary storage. |
| \`std.sort.counting(a)\` | Safe in-place fallback | Uses insertion sort for nonnegative ranges up to 4096; otherwise heapsort. A buffered counting implementation awaits a scratch-array constructor. |
| \`std.sort.radix(a)\` | Safe fallback entrypoint | Currently delegates to insertion sort until a signed-safe radix implementation is validated. |
| \`std.search.binary(a, target)\` | Binary search | Requires ascending sorted input; returns an index or -1. |

Example:

~~~swan
import std

fn main() -> Int
    var values Array<Int> = [9, 2, 7, 1, 5, 2]
    std.sort.auto(values)

    let index Int = std.search.binary(values, 7)
    if index < 0
        std.println("not found")
        return 1

    std.println("found")
    return 0
~~~

Algorithm selection:
- Prefer \`std.sort.auto\` for the default choice.
- Prefer \`std.sort.heap\` when worst-case O(n log n) is important.
- Use \`std.sort.insertion\` for very small or nearly sorted arrays.
- Use \`std.sort.merge\` when stable ordering matters and its O(n²) in-place trade-off is acceptable.
- Binary search is only correct when the array is already sorted using the same ordering.
- The API is currently integer-array-specific; do not assume generic sorting for strings or user-defined structs.
- Bogo sort is not part of the standard library.

### 21.3 \`math\`

Import:

~~~swan
import math
~~~

| Function | Signature | Description |
|---|---|---|
| \`abs\` | \`(Int) -> Int\` | Integer absolute value. |
| \`min\`, \`max\` | \`(Int, Int) -> Int\` | Integer minimum/maximum. |
| \`clamp\` | \`(value, lower, upper Int) -> Int\` | Clamp integer to inclusive bounds. |
| \`pow\` | \`(base, exponent Int) -> Int\` | Integer power by repeated multiplication; use nonnegative exponent. |
| \`factorial\` | \`(value Int) -> Int\` | Iterative factorial. |
| \`gcd\` | \`(left, right Int) -> Int\` | Euclidean greatest common divisor. |
| \`sum\` | \`(Array<Int>) -> Int\` | Sum integer elements. |
| \`absFloat\` | \`(Float) -> Float\` | Floating-point absolute value. |
| \`minFloat\`, \`maxFloat\` | \`(Float, Float) -> Float\` | Floating-point minimum/maximum. |
| \`clampFloat\` | \`(value, lower, upper Float) -> Float\` | Clamp float to inclusive bounds. |
| \`sqrt\` | \`(Float) -> Float\` | Newton iteration (32 iterations); returns 0 for values <= 0. |
| \`powFloat\` | \`(base Float, exponent Int) -> Float\` | Floating-point base raised to an integer exponent. |
| \`sumFloat\` | \`(Array<Float>) -> Float\` | Sum floating-point elements. |
| \`mean\` | \`(Array<Float>) -> Float\` | Arithmetic mean; returns 0.0 for empty input. |

Example:

~~~swan
import math

fn calculate() -> Int
    let distance Int = math.abs(-12)
    let bounded Int = math.clamp(distance, 0, 10)
    let divisor Int = math.gcd(84, 30)
    let total Int = math.sum([2, 4, 6, 8])

    if distance != 12
        return 1
    if bounded != 10
        return 2
    if divisor != 6
        return 3
    if total != 20
        return 4
    return 0
~~~

Floating-point example:

~~~swan
import math

fn average_sample() -> Float
    let samples Array<Float> = [21.5, 22.0, 23.5]
    return math.mean(samples)

fn root_two() -> Float
    return math.sqrt(2.0)
~~~

Numerical limits:
- These are basic source-level helpers, not a complete IEEE/libm implementation.
- Integer operations can overflow; there is no checked-arithmetic guarantee.
- \`factorial\`, \`pow\`, \`sum\`, and \`powFloat\` can overflow for large inputs.
- \`sqrt\` returns 0 for zero and negative input rather than reporting a domain error.
- \`mean([])\` returns 0.0, so check length separately if an empty sample must be distinguished.
- Trigonometry, logarithms, random numbers, matrices, vectors and complex arithmetic are not provided by this module.

### 21.4 \`swanui\`

Import:

~~~swan
import swanui
~~~

SwanUI is a native C++ runtime with a Swan wrapper. It builds a retained view tree, computes layout, and exposes drawing commands for a host renderer. It does not itself create an OS window or directly present pixels. The host must provide a display surface and renderer, forward pointer/keyboard/text/scroll events, resolve image IDs, and render the returned commands.

**Availability:** core view construction, layout, controls, pointer and keyboard dispatch, numeric/string state bindings, accessibility metadata, and scalar animation scheduling are implemented in the checked-in runtime. The library is hosted/user-space code; it is not a freestanding kernel UI library.

#### Context and tree lifecycle

| Function | Purpose |
|---|---|
| \`create_context() -> Int\` | Create a context and its view/state storage. |
| \`destroy_context(context) -> Int\` | Destroy the context. Do not use its handles afterward. |
| \`view(context) -> Int\` | Generic container node. |
| \`vstack(context) -> Int\` | Vertical stack. |
| \`hstack(context) -> Int\` | Horizontal stack. |
| \`add(context, parent, child) -> Int\` | Append a child to a parent. |
| \`set_root(context, node) -> Int\` | Set the root view. |
| \`render(context, width, height, background_argb) -> Int\` | Run layout and create a drawing-command buffer. |
| \`visible(context, node, enabled) -> Int\` | Set visibility. |

View and state handles are opaque integers owned by the context that created them. Do not mix handles from different contexts. Check integer return values for failure where applicable.

#### Components and controls

| Function | Purpose and behavior |
|---|---|
| \`text(context, value)\` | Text node. |
| \`button(context, title, action_id)\` | Button with an application-defined integer action ID. |
| \`image(context, image_id)\` | Image draw command referencing a host-defined image ID; no image-file decoder is included. |
| \`textfield(context, placeholder)\` | Editable UTF-8 text field with focus and backspace support. |
| \`toggle(context, title, enabled, action_id)\` | Boolean toggle with action ID. |
| \`slider(context, value, minimum, maximum)\` | Numeric slider; pointer dragging changes its value. |
| \`scrollview(context)\` | Vertical scroll container. |
| \`list(context)\` | Currently an alias for the vertical scroll-view node, not a virtualized data-source list. |
| \`menu(context)\` | Structural menu container/action IDs; popup presentation is application-managed. |
| \`navigationstack(context)\` | Page stack. Adding children pushes pages; active page is rendered. |
| \`navigation_pop(context, node)\` | Pop a navigation page. |
| \`navigation_depth(context, node)\` | Return navigation depth. |
| \`sheet(context)\` | Create a generic node intended to be presented as a modal sheet. |
| \`present_sheet(context, node)\` | Present modal sheet. |
| \`dismiss_sheet(context)\` | Dismiss active sheet. |

#### Layout and appearance

| Function | Purpose |
|---|---|
| \`padding(context, node, top, right, bottom, left)\` | Set edge padding in pixels. |
| \`spacing(context, node, pixels)\` | Set stack spacing. |
| \`frame(context, node, width, height)\` | Set requested frame size in pixels. |
| \`flex(context, node, weight)\` | Set flex allocation weight. |
| \`background(context, node, argb)\` | Set background color. |
| \`foreground(context, node, argb)\` / \`color(...)\` | Set foreground color. |
| \`font(context, node, pixels)\` | Set font size. |
| \`grid(context, columns)\` | Create a row-major grid with the requested column count. |
| \`geometryreader(context)\` | Flexible container that fills its assigned bounds. |
| \`circle(context, argb)\` | Circle primitive. |
| \`lineargradient(context, start_argb, end_argb)\` | Linear-gradient primitive. |
| \`canvas(context)\` | Canvas container. |
| \`path(context, argb, line_pixels)\` | Path/polyline node. |
| \`path_move_to(context, node, x, y)\` | Set path start/current point. |
| \`path_line_to(context, node, x, y)\` | Append a line segment. |

Colors use packed 32-bit ARGB, \`0xAARRGGBB\`; for example opaque white is \`0xFFFFFFFF\` and opaque black is \`0xFF000000\`. Dimensions and coordinates are pixels represented as \`Float\`.

#### Input, focus and values

| Function | Purpose |
|---|---|
| \`dispatch_pointer_down(context, x, y)\` | Forward pointer press. |
| \`dispatch_pointer_move(context, x, y)\` | Forward pointer movement; used for dragging. |
| \`dispatch_pointer_up(context, x, y)\` | Forward pointer release and activation. |
| \`type_text(context, value)\` | Forward committed text input. |
| \`backspace(context)\` | Delete backward in the focused text field. |
| \`scroll_by(context, node, delta_y)\` | Change scroll offset. |
| \`focus_next(context, reverse)\` | Move keyboard focus forward/backward. |
| \`focused_view(context)\` | Get focused view handle. |
| \`key_down(context, key)\` | Forward a key code; Enter/Space activate focused controls and Escape dismisses a sheet. |
| \`text_value(context, node)\` | Read text-field value. |
| \`toggle_value(context, node)\` | Read toggle state as Bool. |
| \`slider_value(context, node)\` | Read slider value as Float. |
| \`set_action(context, node, action_id)\` | Assign an application-defined action ID. |

The host event loop is responsible for forwarding real OS events to these functions. A button action ID is metadata for the host/application to interpret; SwanUI does not call an application callback by itself.

#### Numeric and text state

Numeric state functions:

- \`state(context, initial Float) -> Int\`
- \`state_set(context, state_handle, value Float) -> Int\`
- \`state_get(context, state_handle) -> Float\`
- \`bind(context, node, state_handle) -> Int\`

String state functions:

- \`text_state(context, initial_value String) -> Int\`
- \`text_state_set(context, state_handle, value String) -> Int\`
- \`text_state_get(context, state_handle) -> String\`
- \`bind_text(context, node, state_handle) -> Int\`

Bindings synchronize supported controls with the explicit runtime state handles. Numeric state is suitable for slider/toggle values (toggle is represented as 0 or 1); text state is suitable for text fields. These APIs are not compiler-integrated property wrappers: \`#state\`, \`#binding\`, \`#observedobject\`, \`#environment\`, \`#query\`, and \`#bindable\` syntax is not provided by this library.

Example:

~~~swan
import swanui

fn build_counter(context Int) -> Int
    let root_view Int = swanui.vstack(context)
    let count_label Int = swanui.text(context, "0")
    let count_state Int = swanui.state(context, 0.0)

    swanui.add(context, root_view, count_label)
    swanui.bind(context, count_label, count_state)
    swanui.set_root(context, root_view)
    return count_state
~~~

A real application updates the state using \`state_set\` when its action/event handler runs, then calls \`render\` again to obtain updated drawing commands. Use a separate text-state handle and \`bind_text\` for text fields.

#### Accessibility

| Function | Purpose |
|---|---|
| \`accessibility_label(context, node, label)\` | Set accessible name. |
| \`accessibility_hint(context, node, hint)\` | Set usage hint. |
| \`accessibility_role(context, node, role)\` | Set semantic role string. |
| \`accessible_label(context, node)\` | Read label. |
| \`accessible_hint(context, node)\` | Read hint. |
| \`accessible_role(context, node)\` | Read role. |
| \`accessibility_child_count(context, node)\` | Count visible/accessibility children. |
| \`accessibility_child_at(context, node, index)\` | Get child handle by index. |

SwanUI exposes accessibility metadata and tree traversal. A platform accessibility bridge still has to map this information to the operating system's accessibility APIs.

#### Scalar animation scheduler

| Function | Purpose |
|---|---|
| \`animate(from, to, duration_ms, easing) -> Int\` | Create scalar animation. |
| \`animate_to(handle, to, duration_ms, easing) -> Int\` | Retarget an animation. |
| \`animation_value(handle) -> Float\` | Read current interpolated value. |
| \`animation_running(handle) -> Bool\` | Check whether it is active. |
| \`advance_animations(delta_ms) -> Int\` | Advance all animations by elapsed milliseconds. |
| \`cancel_animation(handle) -> Int\` | Cancel it. |
| \`destroy_animation(handle) -> Int\` | Release animation handle. |

Easing constants: 0 = linear, 1 = ease-in, 2 = ease-out, 3 = ease-in-out. The host should call \`advance_animations\` with elapsed frame time from its event loop, then read values and update view properties. This is a scalar scheduler; it is not automatically connected to view-property transitions.

Example:

~~~swan
import swanui

fn animate_opacity() -> Int
    let animation Int = swanui.animate(0.0, 1.0, 250.0, 3)
    swanui.advance_animations(16.0)
    let current Float = swanui.animation_value(animation)
    return animation
~~~

#### Rendering command interface

After \`render(context, width, height, background_argb)\`, inspect the generated command buffer with:

- \`swan_ui_command_count(context)\`
- \`swan_ui_command_kind_at(context, index)\`
- \`swan_ui_command_number_at(context, index, field)\`
- \`swan_ui_command_color_at(context, index)\`
- \`swan_ui_command_text_at(context, index)\`
- \`swan_ui_command_image_at(context, index)\`
- \`swan_ui_command_view_at(context, index)\`

The lower-level \`swan_ui_*\` functions are declared in \`stdlib/swanui.swan\` as extern ABI functions. The host renderer consumes these commands and performs actual rasterization/presentation. It must honor clipping rectangles emitted by layout.

#### Complete small UI example

~~~swan
import swanui

fn build_ui() -> Int
    let context Int = swanui.create_context()
    let root_view Int = swanui.vstack(context)
    let heading Int = swanui.text(context, "Swan application")
    let content Int = swanui.text(context, "Ready")
    let action Int = swanui.button(context, "Continue", 100)

    swanui.spacing(context, root_view, 12.0)
    swanui.padding(context, root_view, 20.0, 20.0, 20.0, 20.0)
    swanui.font(context, heading, 24.0)
    swanui.add(context, root_view, heading)
    swanui.add(context, root_view, content)
    swanui.add(context, root_view, action)
    swanui.set_root(context, root_view)
    swanui.render(context, 800.0, 600.0, 0xFF20242A)
    return context
~~~

This example constructs and lays out a view tree. A host application must retain the context, draw the command buffer, forward input events, interpret action IDs, and call render again when state changes.

#### SwanUI unavailable/incomplete features

The following are not supplied as complete features by the current SwanUI library:

- Compiler-integrated \`#state\`, \`#binding\`, \`#observedobject\`, \`#environment\`, \`#query\`, and \`#bindable\` declarations.
- Declarative \`@view\` and \`@tap\` event/view syntax.
- Automatic view-property animation and transition modifiers.
- Advanced text shaping, font fallback and full Unicode layout.
- Image-file decoding and resource loading; image IDs are host-resolved.
- A native OS window manager, display driver, compositor or hardware-accelerated renderer.
- A platform accessibility API bridge.
- A virtualized list/data-source abstraction and automatic menu popup presentation.

### 21.5 Writing correct library-using Swan code

1. Import the exact module filename without the \`.swan\` extension.
2. Use the namespace and function names shown in that module; do not assume APIs from other languages.
3. Match argument and return types exactly. In particular, the current sort/search APIs operate on \`Array<Int>\`.
4. Prefer explicit return types on reusable functions.
5. For SwanUI, create one context, keep all handles within it, set a root, render, and destroy the context when finished.
6. Forward host input events to SwanUI; do not expect the library to poll hardware itself.
7. Treat render output as drawing commands, not as a displayed window.
8. Check the current source and tests when documentation, examples, and compiler behavior differ.

