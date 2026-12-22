# TKYC compiler

## Segmented executable default

The normal driver now links structured **segmented** executables by default.
`--absolute` selects fixed-address output; `--segmented` restores the default.
`--flatten` independently requests a raw image. `-l`/`-lb` export the fixed 64-byte
TKYL v1 binary layout; `-lj` exports JSON on stdout (maps move to stderr with any
layout flag). These options propagate to
the embedded assembler/linker. `-c` defaults to SEGOFF32 object references;
`--absolute -c` requests ABS32 objects. With `-S`, pass the same addressing option
to the later assembler invocation. Legacy `-f` remains absolute/headerless and
rejects explicit `--segmented` or any layout flag.

The compiled ABI requires DS=SS: BP/SP locals and ordinary pointers then share
one offset coordinate system, including pointers passed to separately compiled
functions. CS can be independently placed. Code and data symbol values are
segment-group offsets, not runtime physical bases. No pointer tags, hidden
arguments, runtime base additions, startup code, or VM loader are generated.


VS Code syntax highlighting, live diagnostics, hover, outline, definitions,
scope/member completion and signature help are
available in the [TKYC extension](../editors/vscode/README.md), backed by the
[native language server](lsp/README.md). Build it with `make build_lsp`.

TKYC translates source to typed TKY IR and lowers integer, pointer and float32
operations, control flow, structs, arrays and strings to structured TKY executables.
Compiler 0.8.3 compiles independent translation units into TKYO v2.0 objects and
embeds both assembler and linker. `-c` writes one sibling object; `__entry` selects
a freestanding entry function. No startup or stack initialization is generated.
See [objects, linking, sections and entry points](docs/linking.md) for the driver contract. The agreed calling convention and implemented storage map are documented
in [frame-layout.md](docs/frame-layout.md); supported instructions, labels, directives,
startup limitations and tests are in [assembly-lowering.md](docs/assembly-lowering.md).

## Build and use

The implementation follows the assembler's C++17, `headers/`, `srcs/`, recursive
descent parser, owned AST, visitor, shared-context, and Makefile organization.
Compiler declarations live in namespace `tky`. The CLI links assembler objects
through an isolated driver translation unit, preserving each component's header
include order and avoiding same-named parser/tokenizer headers. Visitor entry points use
`std::any`, as the assembler does. Diagnostics belong to each compilation rather
than process-global static state, allowing repeated independent compilations.

From the repository root:

```text
make build_comp
make build_comp_dbg
make test_compiler
make test_frame_layout
make test_assembly_lowering
make test_lowering_vm
make test_bit_assignment
make test_bit_concatenation
make test_bitseq
make test_power_root
```

On this Windows development machine, use `C:/msys64/ucrt64/bin/mingw32-make.exe`
when `make` is not on PATH. Outputs follow the existing platform-specific
`bin/windows` or `bin/linux` release/debug directories. The executable is `tkyc`;
the assembler remains `tkasm`. A release build also refreshes `compiler/tkyc.exe`
(`compiler/tkyc` on Linux) and creates a root-level `tkyc.exe` (`tkyc` on Linux)
link to the release executable. Windows uses a hard link refreshed on every release
build without administrator privileges; Linux uses a symbolic link.
The Windows release executable includes the MinGW runtimes statically.
`build_asm` and `build_asm_dbg` build the assembler. `build_compiler` and
`build_compiler_dbg` remain aliases for the compiler targets.
`build_all` and `build_dbg` include TKYC.

```text
compiler/tkyc.exe --help
compiler/tkyc.exe --version
compiler/tkyc.exe -v
compiler/tkyc.exe --check compiler/examples/typed_callbacks.tkyc
compiler/tkyc.exe compiler/examples/complete_program.tkyc -o complete_program.tky
compiler/tkyc.exe os.tkyc ds.tkyc -o kernel.tky
compiler/tkyc.exe -s bios.tkyc -o bios_comp.tky > bios_comp_symbols.txt
bin/windows/release/tkyc.exe --tokens compiler/examples/expressions.tkyc
bin/windows/release/tkyc.exe --symbols compiler/examples/directives.tkyc
bin/windows/release/tkyc.exe --frames compiler/examples/integer_calls.tkyc
bin/windows/release/tkyc.exe --emit-ir compiler/examples/control_flow.tkyc -o control_flow.tkyir
bin/windows/release/tkyc.exe --emit-asm compiler/examples/integer_calls.tkyc -o integer_calls.asm
```

Normal compilation writes a structured TKY v1 executable to `-o output.tky`, or
beside the first source with a `.tky` extension when `-o` is omitted. Output names may
use any extension. `-S` and `--emit-asm` still emit assembly text on stdout or
to `-o output.asm`. `--emit-ir` selects IR.

`-v` and `--version` print `TKYC compiler 0.8.3` and exit successfully without
reading a source file or writing output. The version has one definition in
[Version.hpp](headers/Version.hpp).
`--check` produces no output on success.

Lowercase `-s` prints the final linker map while writing the executable.
`-f` selects legacy headerless assembly with sources/definitions/layout in input
order and one shared program scope. With `-f`, `-s` prints final assembler symbols.
It does not use the object linker or accept linker options/object inputs.
`-c` requires one source and no `-o`; it writes a sibling `.tkyo` object.
`--config`/`-T` selects a linker script, and `--flatten` explicitly requests
headerless output. These linker options cannot be combined with inspection modes.
See [the integration guide](docs/linking.md) for complete usage and migration rules.

`--tokens` lists token text, type enum, file, row, and column. `--symbols` lists
scope-qualified symbol IDs, types, storage sizes, addresses, and logical storage
offsets. `--frames` runs assembly planning and prints the finalized ABI layout,
including actual saved registers, positive parameter payload offsets, dedicated
negative local/temporary offsets and per-call cleanup/result buffers. It shares
assembly planning with `--emit-asm`. Exit codes are 0 for success, 1 for source
diagnostics, and 2 for CLI/IO errors. Output files are opened only after all
requested passes succeed. No main function is required to translate a file.

### Multiple source inputs

`tkyc os.tkyc ds.tkyc -o kernel.tky` compiles each source independently and links
the objects in input order. Each source imports its own headers; globals/types are
not implicitly shared. An include-once guard applies within each translation unit,
not across the program. Importing the same implementation into multiple units
can therefore cause duplicate public definitions. Layout directives do not leak
between units. Existing `.tkyo` objects may be mixed with source inputs.

All source inspection modes accept multiple inputs and produce per-unit reports.
`--check` is silent on success and does not require imported implementations.
Outputs cannot overwrite inputs, imports or the linker script. Run
`make test_compiler_objects` for format/linking and production-VM checks.

## Pipeline and API

### Integer power and square root (0.8.0)

`base ** exponent` maps to the VM's `pow` instruction; unary `$value` maps to
`sqrt`. Both require integer operands, convert them to `uint32`, and return
`uint32`, matching the existing unsigned ISA. `$10` is `3`; `$(-1)` interprets
the operand as `4294967295` and returns `65535`. Float operands require an
explicit integer cast. Power results outside uint32 retain the existing VM's
out-of-range conversion behavior; no wrapping or saturation is added.

```c
uint32 power(uint32 base, uint32 exponent) { return base ** exponent; }
uint32 root(uint32 value) { return $value; }
uint32 example() { uint8 n=3; n **= 2; return n + $(81); }
```

`**` binds tighter than multiplication and associates right-to-left:
`2 ** 3 ** 2` is `2 ** (3 ** 2)` (`512`). Unary operators, including `$`,
bind tighter than `**`: `-2 ** 2` is `(-2) ** 2`, and `$x + y` is `($x) + y`.
`**=` evaluates its target once and converts the result back to that target's
type, including the usual narrow/bool and bit-field/range truncation.
Adjacent stars still describe pointer types (`int**`) and prefix dereferences
(`**p`). Write `a * *p` with separated stars for multiplication by a dereference.

IR generation emits separate `pow uint32` and `sqrt uint32` operations **before**
the optimization pass, at both optimization levels. Normal optimization then
proceeds, including constant folding, CSE and dead-code elimination. Remaining
operations lower directly to their matching ISA instructions, never synthesized
multiply loops or function calls. `-O0 --emit-ir` and `-O0 --emit-asm` show the
unoptimized mappings. Constant expressions also support both operators.

Compilation defaults to `-O1`; `-O0` selects the previous baseline and `-O` aliases
`-O1`. See [optimizations](docs/optimizations.md) for passes, correctness boundaries,
API selection, regression tests and reproducible size/performance comparisons.

The [ISA-aware -O1 results](reports/o1-implementation/README.md) compare the
generated images with the preceding compiler. Eligible loops use bottom tests,
ECX counters, invariant register operands and scaled addressing. Pure, fixed-trip
scaled sums can become straight-line arithmetic. None requires a VM or ABI change.

Function attributes [`__interrupt` and `__freestanding`](docs/function-attributes.md)
are extended by [`__entry`](docs/linking.md#entry-functions), which implies freestanding
generation and carries an entry-symbol designation through linking. The existing modes
provide interrupt frame cleanup/`iret` and programmer-owned frames respectively.
Both leave working-register preservation to the programmer. Freestanding assembly
uses `__frame_bytes` to reserve finalized local/temporary storage and supplies its
own exit; C returns are forbidden. Interrupt stack-balance warnings are nonfatal.
See [interrupt_dispatch.tkyc](examples/interrupt_dispatch.tkyc) for a complete example.

File-scope `__asm` is emitted in source order without a generated frame, allowing
stack setup before calling compiled functions. See [inline assembly](docs/inline-assembly.md)
and [freestanding_startup.tkyc](examples/freestanding_startup.tkyc).
The [const qualifier](docs/const.md) follows C object, pointee and aggregate
qualification rules using TKYC's existing type-side pointer/array syntax.

```text
raw source string
  -> Preprocessor: comment removal, object macro replacement, prefixed integers/characters to decimal
  -> Tokenizer: vector<Token>
  -> Parser: ParseResult / owned AST, lexical scope IDs
  -> SemanticAnalysisVisitor: type/name resolution and semantic checks
  -> SymbolCollectorVisitor: symbols, object layout, placement constraints
  -> IRGeneratorVisitor: IRModule with typed instructions and basic blocks
  -> OptimizationPass (default -O1; skipped at -O0): verify -> simplify/promote -> optimize -> verify
  -> FrameLayoutPass: provisional bp-relative storage and typed call layouts
  -> AssemblyLoweringPass (normal compilation / --emit-asm / --frames):
       instruction plan -> actual scratch save set -> final frame layout -> output
  -> Embedded assembler: TKYO v2.0 object per source
  -> Embedded linker: structured TKY v1 executable (or explicit --flatten)
```

[Compiler.hpp](headers/Compiler.hpp) exposes the raw-string API:

```cpp
#include<Compiler.hpp>

auto result = tky::Compiler{}.compileSource(source, "program.tkyc");
if (!result.succeeded()) result.context.errors.reportErrors(std::cerr);
else result.context.ir.print(std::cout);

// SourceInput contains source text and its file path, in that order.
auto program = tky::Compiler{}.compileSources({
    {osSource, "os.tkyc"}, {dsSource, "ds.tkyc"}
});
```

`Compilation` owns the preprocessed first-input string, combined imported/input token
stream, parse tree, diagnostics, symbol/type maps, IR, and frame maps. AST pointers in the
context remain valid for that compilation's lifetime. The context is intended to
stay with its owning compilation. Passes stop before generating IR if an earlier
stage has errors. Semantic analysis first indexes type declarations, provisional
global types and function signatures (including forward references), completes
struct layouts and inferred global bounds, then checks bodies; the public symbol
collector subsequently calculates storage layout. This internal declaration index
is necessary before callback assignments can be checked.

An optional `SourceLoader` callback takes a normalized absolute import path and
returns an optional source string. The default reads files. Imports resolve
relative to the importing file, are loaded once per compilation, and share file
scope. Normalized absolute paths identify imports, so `.` and `..` aliases share
the same guard. A file is marked included before its imports are expanded; later
imports of that file are ignored even while it is still being processed. This
also handles self-imports and circular imports, including imports of the root,
without recursion or duplicate declarations. Missing imports remain diagnostics;
guards do not make invalid recursive types or initializers valid. Object macros
are local to each imported file.
For a virtual source name such as `<source>`, relative imports start at the working
directory; provide a real file path to control that base.

### Headers and forward declarations

Headers use the same guarded `import` syntax as implementation files. Imports
accept any file extension; `.tkyh` is the header convention supported by the
VS Code extension. Keep declarations and struct definitions in headers, and
either pass implementations to the CLI in the desired layout order or import
them from a root file:

```c
// ds.tkyh
struct Node { Node* next; int32 value; }
Node* makeNode(int32 value);

// os.tkyh
import "ds.tkyh";
Node* allocateNode();

// os.tkyc
import "os.tkyh";
int32 boot() { return makeNode(42).value; }
Node storage;
Node* allocateNode() { return &storage; }

// ds.tkyc
import "os.tkyh";
Node* makeNode(int32 value) {
    Node* node = allocateNode();
    node.value = value;
    return node;
}
// Compile with: tkyc os.tkyc ds.tkyc -o kernel.tky

// Alternatively, kernel.tkyc can import implementations explicitly:
import "ds.tkyh";
import "os.tkyh";
[ADDRESS 0x100]
import "os.tkyc";
import "ds.tkyc";
```

The implementations import the headers they need, rather than each other.
Function prototypes add signatures but emit no code, alignment or layout events.
The matching function body determines placement, even when the prototype appears
earlier. Matching repeated prototypes (including after a definition) share one
symbol; conflicting return/parameter types, variadic status, function attributes,
and duplicate bodies are errors. Prototype parameter names are optional and do
not have to match the definition. `()` and `(void)` both mean no parameters.
Definitions still require parameter names; variadic tails retain the named
`...args` syntax. Referenced public functions need a body somewhere in the linked
program; private functions must be defined in their own translation unit. Unused
prototypes and analysis-only header queries need no implementation.

`struct Node;` declares an opaque type that can be completed by one later
definition. Pointers to an opaque type are valid; allocating it by value,
`sizeof(Node)`, or pointer arithmetic requires a complete definition. Full struct
definitions in headers define layout but allocate no program storage. Ordinary
global variable declarations still allocate storage. `extern` variable declarations
are the exception: they describe imported storage without defining it. Object emission and internal linker invocation are integrated into normal
compilation. See [the object/linking contract](docs/linking.md).

### Static storage and imported variables

`static` and `extern` precede the variable type and apply to every declarator in
the declaration (`static int a, b=2;`). `extern` is also accepted on file-scope function declarations; `static` remains
variable-only. Neither applies to parameters, struct fields or type definitions.
`private` restricts file-scope functions/data to their translation unit.

```c
static int seed;             // Zero-filled program-lifetime storage.
static int seed = 20;        // One later initialized declaration is allowed.
extern int imported;        // No storage and no initializer here.

int next(int initial) {
    static int value = initial; // Initialized only on the first visit.
    return ++value;             // Mutable; retains changes between calls.
}
```

File-scope statics have internal-linkage metadata and use the existing constant
global-initializer rules. Block statics retain lexical scope but live outside the
stack frame. Their initializers (including calls and parameter-dependent values)
execute at most once, when the initialized declaration is first reached. Omitted
initializers leave zero-filled storage; struct field defaults, when present, run
once. A later assignment is an ordinary mutable assignment, not another
declaration initializer; use `const` as well to prohibit writes. Matching static
redeclarations share storage, but two explicit initializers are an error. Nested
functions may access an enclosing static because it is not automatic storage.
Literal backing objects in static initializers also use persistent storage.
Initialization guards are not thread-safe and do not handle recursive re-entry
into the same initializer.

Matching `extern` declarations share one symbol and may be resolved by a normal
definition anywhere in the same compilation. Conflicting types, storage classes,
or an initializer on an `extern` declaration are errors. Block-scope externs bind
the imported name only within that scope. Unsized imported arrays are allowed;
operations requiring the complete array size still require a bound. Imported
values are not assumed to be zero or folded into constant initializers, while
their addresses can be used in symbolic initializers.

IR output marks imports as `extern` and private/statics as `internal global`.
Object-ready assembly emits real imports/exports and automatic `.code`, `.data`,
`.rodata` and `.bss` placement. Referenced public prototypes and extern variables
are resolved by the final linker; private functions must resolve within their unit.
See [the integration guide](docs/linking.md) for mangling, section overrides,
entry metadata and cross-unit visibility rules.

## Language contract

File scope and function statements support MSVC-style `__asm { ... }` and single-line `__asm`
using the TKY ISA. Zero-operand `smode` and `amode` are accepted in both forms:

```c
__asm { smode }
__asm amode
```

They are emitted in source order; runtime activation still requires a subsequent
jump. These are runtime instructions, independent of the compile/link output
options `--segmented` and `--absolute`. No mode-switch startup is synthesized.
C variables resolve to sized memory at their actual final
frame/global locations. See [inline assembly](docs/inline-assembly.md) for syntax,
labels, address operations, register/stack rules and intentional MASM differences,
and [inline_assembly.tkyc](examples/inline_assembly.tkyc) for an executable example.

The supplied [grammar](grammar/compgram.grammar) is maintained with the agreed
language changes, including comma-separated variable declarations. The supplied
[behavior notes](grammar/behaviour.txt) are retained. The original grammar began
at `parameterList` and referred to missing productions for programs, declarations,
types, initializers, imports, and directives. [frontend.grammar](grammar/frontend.grammar)
completes those productions from the supplied examples. It does not silently add
C features such as `typedef`, `continue`,
function-like macros, or `#include`.

- Reserved words/directives are case-sensitive. Coordinates are one-based.
- Integer literals accept decimal, hexadecimal (`0x`/`0X`) and binary (`0b`/`0B`)
  notation, with values limited to 32 bits. Binary digits must be `0` or `1`.
  After macro expansion, the preprocessor validates prefixed integers and replaces
  them with decimal text, including in inline assembly. Strings and identifiers
  are preserved. Tokens and IR use decimal integers;
  source coordinates still refer to the original literal or macro use.
- Single-byte character literals such as `'a'`, `'b'`, and `'-'` are integer
  constants with values 97, 98, and 45. The preprocessor converts them to decimal
  text in expressions, macros, declarations, case labels, and inline assembly.
  Supported escapes are `\a \b \f \n \r \t \v \\ \' \" \?`, octal escapes
  of up to three digits, and `\x` followed by hexadecimal digits. Values must fit
  one unsigned byte (0–255). Empty, multiple-byte and unterminated literals or
  invalid escapes are errors. Quotes protect their contents from macros/comments;
  double-quoted strings retain their existing behavior.
- Builtins are `void`, `char`, `bool`, `int8`, `uint8`, `int16`, `uint16`, `int32`,
  `uint32`, and `float32`. `int`, `uint`, and `float` alias the 32-bit variants.
- Variable declarations accept comma-separated names with independent optional
  initializers: `int x, y, z;`, `int x=10, y=20, z=30;`, or `int x=10, y, z=30;`.
  This applies to globals, locals, struct fields and `for` initializers. Variables
  share the complete leading type (so `int* p, q;` declares two pointers), remain
  in the enclosing scope, and initialize in source order. Later local declarators
  can refer to earlier ones. Function parameters still specify a type for each name.
  See [declarations.tkyc](examples/declarations.tkyc).
- Pointer and array suffixes appear before names and apply left to right:
  `char*[4] names` is an array of pointers; `char[4]* names` is a pointer to an
  array. Fixed bounds must be positive 32-bit integer constant expressions.
  An omitted outer array bound is inferred independently for each declarator from
  a nonempty initializer list: `uint32[] x={10,20,30};` declares three elements.
  Character arrays initialized by strings include the terminator in the inferred
  bound: `char[] text="TKY";` has four elements. This applies to globals, locals,
  and fields with defaults. Inner array bounds must be explicit. Missing/empty
  initializers and other expressions that cannot supply a bound are errors.
  Unsized array parameters continue to decay to pointers.
- `#define NAME replacement` supports recursively expanded object macros, in
  source order, outside strings, character literals and comments. Whole identifiers are replaced;
  recursive expansions and duplicate definitions are errors. Both `//` and `/* */`
  comments are removed without merging neighboring tokens. Comment newlines and
  original token coordinates survive; expansion tokens point to the macro use.
- All expression operators and precedence in the supplied grammar are supported.
  Assignments associate right to left, postfix chains associate left to right,
  and `else` binds to the nearest unmatched `if`. Empty statements remain explicit
  AST nodes. A loop's body is exactly the following statement.
- `n[low : high]` extracts inclusive bits numbered from zero at the least
  significant bit. For example, `int8 v=0xba; v[0 : 5]` produces `0x3a` (58)
  with type `int8`. The result retains the source primitive type. A range on a
  writable primitive object supports `=`, compound assignments, and prefix/postfix
  `++`/`--`. For example, `v[0 : 3] = 5` changes `0xba` to `0xb5`.
  Writes truncate the converted RHS to the
  range width and preserve all other bits; an assignment expression returns the
  truncated range value. Compound assignments operate on the extracted value.
  The target address and bounds evaluate once before the RHS. The final merge
  preserves changes the RHS made outside the range. Const objects and temporaries
  are read-only. Ranges have no address, so `&v[0 : 3]` is invalid; chained extractions
  remain readable but cannot be assignment targets.
  Arrays, pointers, structs and functions are rejected;
  an array element may be extracted, e.g. `values[i][0 : 5]`.
  Integer bound expressions must satisfy `0 <= low <= high < sizeof(n)*8`;
  invalid constant bounds are diagnosed, and runtime bounds must obey the same
  contract. Source and bounds evaluate once, left to right. Extraction uses
  logical shifts and masks, including full-width ranges without a shift by 32.
  Constant bounds use a precomputed mask. `float32` extraction reinterprets its
  IEEE-754 bits, returning a `float32` with the extracted bit pattern, without
  numeric conversion. Ordinary array/pointer `n[index]` is unchanged.
  `n[:]` is shorthand for `n[0 : sizeof(n)*8-1]`, with identical reads, writes,
  compound assignments, and updates. Arrays and pointers still cannot be sliced.
- `bitseq` declares a per-variable view on primitive or complete struct storage:

  ```c
  uint32 instruction = bitseq {
      uint8 opcode, destination: 3, source: 3, uint16 immediate
  };
  instruction = 0;
  instruction.opcode = 0xab;    // bits 31..24
  instruction.destination = 5;  // bits 23..21
  instruction.immediate = 42;  // bits 17..2; bits 1..0 are unused

  struct disk_addr { uint8 id; uint16 LBA; }
  disk_addr x = bitseq { uint8 disk, uint16 sector };
  x = 0x0004ab;                // x.disk == 0, x.sector == 0x04ab
  uint32 packed = (uint32)x;   // 0x000004ab
  ```

  Fields pack from the highest bit of the backing storage downward. Their total
  width must not exceed `sizeof(backing)*8`; unused bits remain at the bottom.
  Typed fields use their primitive storage width and preserve their type;
  `name: width` fields use `uint32`, with constant widths in 1..32. A trailing
  comma is accepted. Bitseq declares no value initializer or extra storage:
  automatic objects are not zeroed by this syntax, while static/global objects
  retain normal storage-duration rules and existing struct field defaults.
  Field writes truncate to their widths and preserve surrounding bits, including
  padding; simple/compound assignments and prefix/postfix updates are supported.
  Fields have no independent address; the whole object does. Const qualifications
  are respected. Bitseq fields can be used directly as operands of `@` with their
  declared widths, or read through the normal bit-extraction syntax.
  A struct overlay may use entirely different names and widths from the native
  struct. On that variable, dot access uses the overlay's fields; ordinary struct
  copies still expose the native fields. The struct definition, size, and ABI are
  unchanged. Integer assignment to a struct-backed sequence packs the low bytes
  in big-endian order, zero-extending beyond 32 bits for larger structs. Conversion
  back to a primitive reads the lowest 32 bits and applies normal numeric casts.
  Runtime expressions can use a numeric cast or assignment to a numeric variable;
  ordinary struct-copy behavior is retained between compatible backing types.
- `a @ b @ c` concatenates bits with the leftmost operand highest and the rightmost
  lowest. Its result is always `uint32`; excess high bits are truncated. For example,
  `0b101 @ 0b11` is `0b10111` (23), and `v[0:3] @ v[4:7]` swaps two nibbles.
  Variables and other runtime values require explicit ranges (`v[:]` includes all
  bits). Integer constants and integer constant expressions contribute the smallest
  unsigned width that holds their 32-bit pattern: zero contributes one bit, negative
  constants contribute 32 bits, and leading zeros in literal spelling do not pad.
  Use an explicit range to pad a constant, e.g. `1 @ 0[0:7]` is `0x100`.
  Nested concatenations retain their packed width, capped at 32; parentheses do not
  introduce padding. Runtime range bounds are supported and evaluated once along
  with their source, left to right. Valid bounds follow the bit-extraction contract.
  `@` is left-associative, binds tighter than shifts and looser than addition, and
  produces a nonassignable value. Normal casts and assignment conversions apply to
  the result, e.g. `uint8 low = a[:] @ b[:]` retains the low eight bits. Unsliced
  float constants are not integer patterns; float bit ranges concatenate raw bits.
- `sizeof(type)` and `sizeof expression` produce a `uint32` constant byte count
  using target storage layout, including packed structs and 4-byte pointers and
  named `funcptr` types. Type operands use TKYC syntax, e.g. `sizeof(int[3])`.
  Expression operands are type-checked but never executed: `sizeof(i++)` leaves
  `i` unchanged, and `sizeof(*p)` never reads through `p`. Arrays retain their
  complete bounds; string literals include their terminator (`sizeof("TKY")`
  is 4). Array parameters have already become pointers and therefore measure 4.
  Bounds, case labels, initializers and placement/alignment directives can use
  `sizeof`, e.g. `char[sizeof(Record)] bytes` or `sizeof(a)/sizeof(a[0])`.
  Void, function designators and incomplete arrays are errors. Variable-length
  arrays remain unsupported; all explicit bounds must be positive constants.
- `for (initializer; condition; updates)` follows C evaluation order: run the
  initializer once, check the condition before each iteration, then run updates
  after the body. Each clause may be omitted; an omitted condition is true.
  TKYC also accepts `for (condition; updates)` as shorthand for
  `for (; condition; updates)`, so `int i=0; for(i<10; i++);` is valid.
  This two-clause shorthand extends standard C. It supports comma-separated
  updates and optional condition/update clauses; declarations require the full
  three-clause form. `break` exits without running the updates.
- Struct fields retain declaration order and optional default initializers.
  Members can be selected through an object or a pointer using `.`. Aggregate
  lists initialize fields/elements in order; `{0}` explicitly zeroes the object.
  Omitted aggregate elements are zeroed; omitted struct fields can use defaults.
  Lists support C brace elision and designators such as `.deadline=10000`,
  `.nested.field=42`, and `.items[2]=20`. Subsequent positional values continue
  after the selected subobject; later initializers override earlier ones.
  Array bound inference accounts for elided braces and designated indices.
- Struct compound literals use `(timer){address, deadline}` or the C spelling
  `(struct timer){address, deadline}`. They are writable objects: take their
  address with `&(timer){...}`, select members directly, pass them by value,
  or return them. Local literals use automatic frame storage initialized at
  evaluation, with one fixed allocation per syntactic occurrence per call.
  File-scope literals have static storage and require constant initializers.
  TKYC additionally accepts `timerlist[0] = {address, deadline};`, using the
  target's struct type. Assignment evaluates the target once and builds the
  complete value before copying it, including when initializers read that target.
  Strict C writes this assignment as `timerlist[0] = (timer){address, deadline};`.
  A pointer cast such as `(timer*){...}` retains inline-array semantics and
  produces a pointer, rather than a struct value. Tagged types (`struct timer`)
  are accepted in type positions, and struct definitions may end with `;`.
  See [struct_initializers.tkyc](examples/struct_initializers.tkyc).
- A pointer-cast declaration initializer followed by a string is placement syntax:
  `char* p = ((char*) &buffer[0]) "TKY";`. It emits a string copy and returns the
  destination pointer. `*charPointer = "text"` also requests a string copy.
  Strings stored in fixed arrays include a terminator in their bounds check.
- Inline array call arguments take their element type and bound from the typed
  signature: for `int32 sum(int32 base, int32[5] values)`,
  `sum(50, {50,60,70})` initializes an `int32[5]` temporary, zeroing the remaining
  two elements. Too many elements or incompatible values are semantic errors.
  Pointer/unsized-array parameters supply the element type and infer the count.
  A raw callback must use an explicit concrete pointer cast:
  `raw(50, (int8*){50,60,70})`. Bare braces in raw calls, scalar casts of braces,
  and `(void*){...}` are errors. `(int8*){...}` fails matching against `int32*`.
  A matching typed pointer cast retains the signature's fixed bound.
  Each literal has caller-frame storage; only its address is passed. Its lifetime
  ends when the caller returns. A loop reinitializes the same syntactic literal's
  slot on each evaluation; recursion gets a fresh frame. Nested arrays and struct
  elements use the same recursive initializer checks and layout as declarations.
  See [inline_arrays.tkyc](examples/inline_arrays.tkyc).
- A function name and its address have the same callable signature/code address.
  Named `funcptr` values check the return and ordered parameter types when assigned,
  and check argument counts/types when called. Ordinary pointer calls retain typed
  arguments but omit signature matching. Their IR return is a provisional 32-bit
  word in EAX, which can be cast by the caller. Use a typed callback for a float
  or aggregate return so the caller applies the corresponding ABI.
- [Variadic functions](docs/variadic-arguments.md) declare a final untyped named
  parameter, e.g. `int sum(int count, ...values)`. The tail is a `uint32*` to
  source-ordered four-byte slots. Numbers and pointers are supported; arrays
  decay to pointers, and structs must be passed by pointer. Float slots preserve
  their bits and can be read through a `float32*` cast. Empty tails pass null.
  A callback signature uses an unnamed final marker, e.g. `funcptr F->int(int,...);`.
- Arrays decay for pointer arguments, and address-of a fixed array supplies its
  first-element address, matching the supplied `name3`/`&name3` example. Object,
  function, lvalue, update, arithmetic, call, return, and break rules are checked.
- Types and functions may be referenced before their declaration in the same
  lexical scope. Globals are indexed before bodies; local variables become visible
  at their declaration. Functions have their own parameter/body scope, blocks and
  for statements have child scopes, and unbraced branch/loop bodies have child
  scopes. Shadowing across scopes is allowed; duplicates in one scope fail.
- Noncapturing nested functions are emitted as separate scoped functions. Capturing
  an enclosing automatic variable is diagnosed because closure representation is
  still unspecified. Conservative return-flow analysis requires non-void functions to return on every detected exit;
  constant infinite loops and complete returning switches are recognized.

Tokenizer errors, parse errors, and semantic errors retain source context. Parser
recovery synchronizes at statement/declaration boundaries, closing braces, and
switch labels, keeping the scope stack balanced. A syntax-error AST can be inspected,
but it is never passed into semantic or IR generation.

## Symbols, addresses, and layout

The target has 32-bit pointers/function pointers. Scalar storage is 1, 2, or 4
bytes. Struct fields are provisionally packed without implicit padding; arrays use
the element storage size as their stride. This is an explicit frontend layout policy,
with the agreed [stack/register ABI](docs/frame-layout.md). Struct cycles by value, invalid array bounds,
and address/size overflow are errors. Pointers to recursive structs are legal.

`CompilerContext::symMap` maps `(scope ID, name)` to stable entries in `symbols`.
Type identities include their defining scope. Entries distinguish data, functions,
parameters, locals, and sections. Parameters and locals carry offsets in a logical
per-function storage sequence, **not machine stack addresses or finalized frame
positions**. Functions report storage size zero until instruction sizes exist.

Layout replays source order and iterates up to 32 passes to settle forward section
references, following the assembler's approach:

- `[ADDRESS expression]` resets the global cursor for what follows.
- `[SECTION "name"]` registers the cursor as a symbol on its first declaration;
  reopening the section changes the current section, preserving that first anchor.
- `[ALIGN expression]` aligns the cursor and each following global allocation to
  that positive boundary. `[ALIGN NONE]` returns to byte alignment.
- Directive expressions use checked integer arithmetic and section symbols.
  Known invalid values, division by zero, invalid shifts, and nonconverging layout
  are errors. Macro-expanded integer expressions can also be array bounds.

Absolute data addresses and a first function's start can be known. A function's
size cannot be known until its IR is lowered to variable-length TKY instructions.
After a function, the cursor and affected symbols therefore remain relocatable
until an independent ADDRESS resets it. Section-dependent directives that depend
on those code sizes are preserved as symbolic IR layout constraints. No estimated
instruction lengths or guessed final addresses are exposed. Unsatisfiable purely
data-dependent constraints fail in the frontend.

## IR and backend handoff

[IR.hpp](headers/IR/IR.hpp) defines structured IR, and `IRModule::print` writes a
readable `.tkyir` form. This is inspired by LLVM IR, rather than LLVM-compatible
syntax or an LLVM dependency. It carries:

- Type definitions, callback signatures, struct sizes and field offsets.
- Ordered section/address/alignment/symbol placement events for backend replay.
- Global objects and their known or relocatable addresses; terminated basic blocks.
- Typed SSA temporaries, named storage slots, loads/stores, explicit conversions,
  arithmetic/comparisons, pointer offsets with byte strides, and aggregate operations.
- Calls with typed arguments; `call_raw` explicitly marks unchecked indirect calls.
- Branches, switches with fallthrough edges, returns, and short-circuit phi nodes.
- String-pool entries, copies including terminators, aggregate zeroing/defaults,
  and source tokens on instructions/layout events.
- Anonymous inline arrays hoisted as entry-block allocations, initialized at the
  evaluation site and passed through the existing typed pointer call metadata.

Local slots are allocated once at function entry. Address generation ensures that
updates and compound assignments evaluate a target once. Short-circuit right operands
live only in their conditional blocks. Constant global initializers are encoded
in their definitions as data, including arrays, structs, strings and symbolic
addresses. Omitted bytes are zero. This required constant-object formation does
not introduce an optimization pass or fold executable expressions. Global initializers
may read other globals whose initial stored values can be evaluated, including
forward references, scalar conversions, and known array/struct subobjects.
Dependencies are cached per compilation; cycles, calls, updates, assignments and
reads of unknown memory are semantic errors. A global copies its dependencies'
initial values; later runtime writes do not change that initialized value.
Pointer arithmetic retains element-size scaling; cast to `uint32` first for byte
address calculations. The image contains no generated initialization function.
Array and nested-struct defaults use bounded IR loops, avoiding source-size expansion.
Literal pools and hoisted nested functions are emitted after
the source definitions that have ordered placements. Backend emission honors the
VM's big-endian encoding and leaves assembly to the existing assembler.

The agreed ABI and concrete frame layout are implemented as metadata by
`FrameLayoutPass`; see [frame-layout.md](docs/frame-layout.md). Float32 literals,
arithmetic, comparisons, truth tests, signed/unsigned integer conversions and scalar
calls now lower to the existing VM instructions; see
[float lowering](docs/assembly-lowering.md#float32-lowering) and
[float32_calls.tkyc](examples/float32_calls.tkyc). Phi edge copies support nested
short-circuit expressions and loop defaults, including parallel-copy cycles.
Struct parameters copy by value; struct returns use caller-owned hidden buffers.
Signed division/remainder truncate toward zero, signed right shifts extend the sign,
and pointer differences divide the byte distance by the element stride.
[complete_program.tkyc](examples/complete_program.tkyc) combines these features.
Assembly selection eliminates dead pure SSA computations and keeps eligible
single-use scalar chains in EAX. Integer literal casts select immediates; shared
values retain independent storage. Memory effects, traps and floating status are
preserved. See [value liveness](docs/assembly-lowering.md#value-liveness-and-expression-chains).
At `-O1`, eligible scalar SSA values can use persistent registers, phi values are
coalesced with their inputs, and ordinary temporary stack slots can share storage
when their live ranges do not overlap. `-O0` retains the previous allocation policy.
O1 also captures eligible typed inline-assembly outputs, coalesces canonical
integer copies, rotates simple loops with zero-trip guards, and hoists loads only
after a bounded distinct-object proof. Balanced compiler-only leaf functions can
use compact bulk-save frames. The [optimization review implementation and
measurements](reports/o1-review/README.md) lists the changes, safety fallbacks,
regression commands and comparisons against saved compiler iterations.
This is the project's TKYC grammar and 32-bit TKY ABI, with C/GCC-style scalar
semantics where applicable, rather than an implementation of every GCC C extension.
Normal compilation emits and links relocatable objects into a structured `.tky`
executable; `-S`/`--emit-asm` retain assembly-only output. No startup is synthesized.

## Verification and examples

[frontend_tests.cpp](tests/frontend_tests.cpp) checks the seven unmodified positive
examples, precedence/AST shape, scoped names, macros and source locations, imports,
callback compatibility, invalid lvalues/returns/aggregates, directive convergence,
overflow, and IR block/branch/result invariants. It uses ordinary C++17 and the
standard library, with assertions in the standard library enabled for test builds.
[frame_layout_tests.cpp](tests/frame_layout_tests.cpp) additionally checks caller/callee
offset agreement, aggregate values/results, saved registers, nested calls/functions,
materialization, phi scratch, slot isolation, malformed IR, and frame overflows.

The original [source.tkyc](examples/diagnostics/source.tkyc) is retained as a
negative fixture: its import is absent from the supplied files, and it includes
intentional duplicate declarations, a mismatched callback, and undeclared argument
names. It must not be treated as a passing example.
