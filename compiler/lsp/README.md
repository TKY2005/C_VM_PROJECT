# TKYC language server

`tkyc-lsp` implements LSP over stdin/stdout and links TKYC's C++17 frontend
directly. It supports file documents, UTF-16 positions, full document updates,
diagnostics, hierarchical document symbols, hover, go-to-definition, completion,
and signature help.
See the [VS Code extension](../../editors/vscode/README.md) for installation.

From the repository root:

```sh
make build_lsp
make test_lsp
make test_compiler
```

On Windows, use `C:/msys64/ucrt64/bin/mingw32-make.exe` if `make` is unavailable.
The server is written to `bin/windows/release/tkyc-lsp.exe` or
`bin/linux/release/tkyc-lsp`. Windows builds statically link the MinGW runtimes.
The stdio protocol is the default; `--stdio`, `--help`, and `--version` are accepted.
All logging goes to stderr. The JSON dependency is pinned and vendored with its
license under [vendor](vendor/README.md).

## Integer power and square root (server 0.7.0)

`base ** exponent`, `target **= exponent`, and `$value` use the shared compiler
parser and integer type checker. Operator hovers describe unsigned `pow` / `sqrt`
semantics and precedence; navigation and completion inside operands are retained.
The existing extension 2.8.0 package bundles this updated server.

## Multi-input programs (server 0.5.0)

The VS Code extension's `tkyc.sourceFiles` setting lists ordered inputs, just like
`tkyc os.tkyc ds.tkyc -o kernel.tky`:

```json
{ "tkyc.sourceFiles": ["os.tkyc", "ds.tkyc"] }
```

Paths are relative to the first workspace folder, or absolute. Changing the list
restarts the server. Other LSP clients can provide `initializationOptions.sourceFiles`
with an ordered array of file paths; relative paths use `rootUri`, or the server's
working directory if no root URI is provided.

Configured inputs and their imports are analyzed together using
`Compiler::compileSources` in legacy aggregate Query mode, with shared file scope
and include-once guards for program navigation. This editor index is not the CLI's
independent Object-mode compilation model; per-unit CLI diagnostics remain authoritative
for cross-unit visibility (including identically named private definitions).
Go-to-definition follows header prototypes and calls to the implementation
in another input. Unsaved buffers override disk contents for both imports and
explicit inputs. File watcher events also invalidate snapshots for configured
sources, including missing inputs. Header-only editing uses the configured program
even if no implementation is open. Missing referenced implementations and signature
conflicts are diagnosed without generating code. Recovery queries retain all inputs
after an unfinished declaration in an earlier file.

The server does not scan arbitrary workspace files for implementations. An empty
source list preserves standalone/import-driven analysis; unrelated documents stay
standalone even when a program is configured.

## Analysis and document ownership

`Compiler::compileSource(source, path, loader, CompilationMode::Analysis)` runs
preprocessing, tokenization, parsing, semantic analysis and symbol collection.
It skips IR generation and frame layout. The normal compiler API defaults to
`CompilationMode::Full`; command-line compilation retains its existing behavior.
Backend-only diagnostics, including IR-based interrupt stack warnings, are not
part of editor analysis.

The server owns open document buffers and compilation snapshots. Its source
loader checks these buffers before reading an import from disk, so imports can
be edited or created without saving. Open documents are analyzed as candidate
roots; the broadest open translation units provide diagnostics and navigation
for their imports. This preserves TKYC's shared file scope when an imported
fragment refers to declarations in its parent. If multiple independent roots
share an import, diagnostics are combined and navigation uses the first root in
the deterministic ordering. Imported declarations retain their original file and source ranges. AST nodes
and symbol IDs belong to their owning snapshot and never cross compilations.

Edits are debounced for 150 ms. A reader thread queues protocol messages while
the event loop performs analysis. Newer queued edits suppress diagnostic
publications from an obsolete analysis. Document versions reject older updates;
queries flush pending analysis before answering. Diagnostics are combined and
deduplicated across open roots and cleared when a dependency stops being used.
File watcher events for loaded or missing imports trigger analysis. Each root
snapshot records its transitive imports, including missing files. Edits, closes
and watcher events rebuild only affected roots; unrelated snapshots retain their
diagnostics, navigation indices and query compilations. New document versions
with identical text reuse the snapshot and publish the current version. Batched
watcher events invalidate every affected importer. Shared imports are read once
per refresh. Affected roots still run a complete frontend analysis; compiler
passes are not incrementally patched.

## Source ranges and recovery

Tokens carry original UTF-8 byte spans. Preprocessing preserves the whole
original macro use and numeric/character literal span even when replacement text
has a different length. The server converts byte positions into zero-based
UTF-16 line/character ranges. File URIs are percent encoded; paths are normalized,
including Windows drive-letter case, and imports resolve relative to their file.

Go-to-definition follows resolved symbol identities, struct fields, named types,
and import paths. Hover shows declaration types and function signatures. Document
outlines include functions, parameters, variables, structs, fields and callback
types, scoped to the requested source file.

`sizeof(type)` and `sizeof expression` use the compiler's target layout and
diagnostics. Hovering `sizeof` shows its resolved `uint32` byte count for a valid
translation unit, including occurrences in array bounds and parameter types.
Operands retain type/name/member navigation. The operator itself has no
go-to-definition target. Macro hovers retain the original macro span, and invalid
or incomplete expressions show the operator contract without an invented value.

Bit extraction `n[low : high]` uses the shared compiler parser and semantic
checks. Hover over the bracket range shows the source primitive result type and
inclusive-bound contract; operand and bound names retain hover and navigation.
Writable ranges accept simple/compound assignment and prefix/postfix updates;
hover explains truncation and preservation of surrounding bits. Const sources,
temporary values, and address-of on a range receive compiler diagnostics.
The whole-value form `n[:]` uses the same type and write rules. Concatenation `@`
has operator hover explaining its `uint32` result, minimum integer-constant widths,
explicit variable ranges, and low-32-bit truncation. Diagnostics, operand navigation,
completion, and signature help use the shared compiler semantics, including dynamic
range bounds and incomplete concatenation expressions.
Completion and signature help also work inside range bounds, including incomplete
expressions. Arrays, pointers, structs, functions and invalid constant bounds
receive the same diagnostics as the compiler.

The existing parser recovers at statement/declaration boundaries. Recovered
declarations can still appear in the outline. A syntax error prevents semantic
analysis, so unresolved references return no hover or definition rather than
using an older snapshot. Preprocessor macros do not have a separate definition
index: a use expanded to a symbol navigates to that symbol. Inline assembly has
syntax highlighting and frontend diagnostics but no symbol navigation yet.
References, rename and formatting are not advertised.

## Completion and signature help

Bitseq layouts use the shared declaration parser and storage-size checks. The
keyword has a layout-contract hover; field hovers show type and bit count.
Dot completion and go-to-definition use the per-variable overlay rather than
the backing struct's native fields. Layout fields appear under their variable
in the document outline. No initializer or extra storage is introduced by a view.

Version 0.2 adds `textDocument/completion` (trigger: `.`) and
`textDocument/signatureHelp` (triggers: `(` and `,`, retrigger: `)`). Completion
items include explicit UTF-16 text edits that replace the entire identifier,
including text after the caret. Results are prefix filtered and marked incomplete
so the client refreshes visibility and member types as the user types.

Queries reuse the existing analysis whenever preprocessing/loading/parsing
succeeded, including snapshots with semantic diagnostics. Only syntax/loading
errors require a lazily owned `CompilationMode::Query` recovery compilation. Its
parser records lexical scopes and preserves unclosed blocks at EOF. Recovery
diagnostics are never published; ordinary `Analysis` and `Full` compilations
remain strict. Queries read only the snapshot's source buffers and imports,
including unsaved files. An affected edit replaces both analyses together.

Tokens and reference intervals are indexed by file and byte position. Cursor
lookups use binary search, paths and declaration descriptions are cached per
snapshot, and ASCII position conversion avoids rescanning lines. Completion and
signature help read indexed token prefixes without copying the full token stream.
Only expression/member queries copy a filtered semantic context; ordinary
identifier completion reads the snapshot directly. Release server builds use
`-O2` (overridable with `LSP_OPT_FLAGS`).

Visible symbols are filtered by scope ancestry, declaration position and owning
function. Functions, globals and types retain TKYC's forward visibility; locals
must already be declared. Nearest names win and noncapturing nested functions
exclude enclosing automatic variables. Member and callee fragments are parsed
with `Parser::parseExpressionFragment` and evaluated by the existing semantic
visitor in the filtered context. No separate language expression grammar is
maintained in the server.

Member queries support objects, pointers using TKYC's `.`, nested members,
array indices, grouped/cast expressions, and typed call results. Signature help
supports functions and named callbacks, including callback fields. Parameter
labels use UTF-16 spans and preserve declared array bounds and function parameter
names. Delimiter tracking distinguishes commas in nested calls, array indices,
aggregate lists, strings and comments from argument separators. Raw pointer
calls and interrupt entries do not receive typed signature help.

Lexical exclusion suppresses suggestions inside comments, strings, character
literals, macro definitions and inline assembly. An unfinished declaration or
function/loop header can still lose its recovered declaration; unrelated errors
in declaration indexing can limit available types and locals. The server uses
current recovered nodes rather than stale symbols from a prior document version.

## Verification

[protocol_tests.py](tests/protocol_tests.py) launches the real executable and tests
framing, lifecycle, diagnostics and clearing, edit versions, burst updates,
shadowing, outlines, types and members, unsaved imports, disk changes, macro spans,
UTF-16 positions, CRLF and Unicode paths. The compiler frontend suite also checks
that analysis mode retains symbols and diagnostics without generating code.
The extension has TextMate grammar and real VS Code integration tests.

The protocol suite covers `sizeof` diagnostics, values, operand navigation,
completion and signature help, alongside snapshot reuse and transitive/batched
import invalidation. Run the repeatable latency benchmark separately (it has no
machine-dependent pass/fail thresholds):

```sh
python compiler/lsp/tests/benchmark.py bin/windows/release/tkyc-lsp.exe
```

[benchmark.py](tests/benchmark.py) opens 20 independent roots with 100 globals
each and measures initial analysis, single-root edits and member completion over
the real stdio transport. Use `--roots`, `--symbols` and `--samples` to vary the
workload. Compare builds with the same options on an otherwise idle machine.

Windows measurements for this workload (7 edits, 30 repeated completion queries;
optimized ranges cover two runs):

| Operation | Previous build | Optimized build |
| --- | ---: | ---: |
| Initial analysis of 20 documents | 956.6 ms | 84.2–144.5 ms |
| Single-document edit, median | 1,100.2 ms | 5.4–9.1 ms |
| First member completion | 35.6 ms | 0.55–0.82 ms |
| Repeated member completion, median | 16.7 ms | 0.32–0.46 ms |

These are local benchmark results, not latency guarantees. The optimized build
combines snapshot/query changes with `-O2`; the previous build used the old flags.

Protocol and client integration follow the [LSP specification](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/)
and Microsoft's [language server extension guide](https://code.visualstudio.com/api/language-extensions/language-server-extension-guide).
