# TKYC Language Support

VS Code support for the TKYC compiler in this repository:

- Syntax highlighting for TKYC types, control flow, attributes, directives,
  macros, comments, strings, character/numeric literals and inline assembly.
- Bracket pairing, automatic closing, commenting and indentation.
- Live compiler diagnostics, including imported files and unsaved edits.
- `.tkyh` headers with function prototypes and opaque struct declarations.
- Document outline, declaration/signature hover and go-to-definition for
  variables, parameters, functions, structs, fields, named types and imports.
- Scope-aware completion for visible declarations, named types, builtin types
  and language keywords. Nearer declarations hide outer names, later locals
  are excluded, and nested functions do not suggest unsupported captures.
- Struct field completion after `.` for objects, pointers, nested members,
  indexed arrays, casts and typed call results.
- Signature help after `(` and `,` for functions and typed callbacks, including
  parameter names, declared array bounds, and the active argument.
- `sizeof` keyword completion, diagnostics and hovers showing target byte counts,
  with navigation and member completion inside its unevaluated operand.
- Variadic function and callback diagnostics, ellipsis highlighting, and signature
  help for named `...args` tails and variadic callback types.
- Inclusive bit extraction `n[low : high]`, with operator highlighting, result-type
  hover, primitive/bound diagnostics, and completion/navigation inside bounds.
  Writable ranges support assignment, compound assignment, and `++`/`--`, with
  const/temporary diagnostics. The full-width shorthand `v[:]` supports the same
  operations. Bit concatenation `@` has highlighting, hover and range diagnostics.
  Version 2.8.0 bundles server 0.7.0, retaining multi-input programs, guarded headers,
  function prototypes and opaque struct declarations.
- Inline assembly `smode` and `amode`, including case-insensitive highlighting
  in block and single-line forms and zero-operand validation by the bundled server.
  The existing 2.8.0 VSIX is refreshed with this grammar and rebuilt server;
  the extension version remains 2.8.0.
- Integer exponentiation `**` / `**=` and unary square root `$`, with operator
  highlighting, instruction/type hovers and integer-operand diagnostics.
- Per-variable `bitseq` layouts on primitive and struct storage, with keyword
  highlighting, size diagnostics, field completion, type/width hovers, navigation,
  and nested outline entries. Fields pack highest first; unused bits stay lowest.

The extension starts the bundled native `tkyc-lsp` server. It does not invoke
the compiler CLI or create bytecode while you type. Editor analysis stops before
code generation; build the program normally to see backend diagnostics.

## Build and try it

Requirements: Node.js 22 or newer, npm, a C++17 compiler and GNU Make. Windows
builds use the repository's MinGW toolchain (`C:/msys64/ucrt64/bin`); put another
toolchain on PATH and set `TKYC_MAKE` to override the make executable. Python 3
is needed for server protocol tests.

From this directory:

```sh
npm ci
npm run build
```

Open **this directory** in VS Code and press **F5**, selecting **TKYC Extension**.
The Extension Development Host opens the repository. Open any TKYC source to
activate the extension. The build copies the native executable from the
repository's release output into the extension's `server` directory.

To create an installable VSIX:

```sh
npm run package
```

In VS Code, run **Extensions: Install from VSIX…** and select the generated `.vsix`.
The package includes its runtime npm dependencies and the server for the platform
on which it was built. Build on Linux to create a Linux package; the Windows
package contains a Windows executable. The VSIX is marked with the build platform
and architecture. This is a local development package and
is not published to the Marketplace.

## Configuration and troubleshooting

- `tkyc.sourceFiles`: ordered inputs for one shared-scope program, matching
  the compiler command line. Paths are relative to the first workspace folder,
  or absolute. Changing this list restarts the server. For example:

  ```json
  { "tkyc.sourceFiles": ["os.tkyc", "ds.tkyc"] }
  ```

  The server resolves header declarations to definitions across these files,
  including unsaved implementations and header-only editing. An empty list
  preserves ordinary single-file/import analysis. Unrelated files are not added
  to the program automatically. Compile with `tkyc os.tkyc ds.tkyc -o kernel.tky`;
  importing implementations explicitly remains supported too.
- `tkyc.serverPath`: optional absolute path to a custom `tkyc-lsp` executable.
  Changing it restarts the server.
- `tkyc.trace.server`: `off`, `messages` or `verbose` for protocol tracing.
- **TKYC: Restart Language Server** reconnects open documents after rebuilding
  or changing the server.
- **Output → TKYC Language Server** shows startup errors and server logs.

This version supports saved file locations, including dirty editor buffers and
imports whose files exist only as open documents. Untitled buffers and virtual
document schemes are not connected to the server. Syntax errors retain recovered
outline entries; navigation is limited to references resolved in the current
analysis. Completion and signature help reuse the current analysis, with a cached
recovery analysis for unfinished bodies and calls; they do not change
compiler diagnostics. Queries reuse the compiler's expression parser and type
checker. An unfinished declaration/header or unrelated declaration error can
limit available suggestions. Comments, strings, macro definitions and inline
assembly do not offer C-language suggestions. Raw pointer calls have no typed
signature help. Rename, references and formatting remain for later versions.
The extension requires a trusted workspace to launch its native executable.
Unrelated document edits reuse existing translation-unit snapshots. Changes to
an import invalidate its importers, including transitive and unsaved dependencies.

## Tests

From the repository root, `make test_lsp` runs the server protocol tests and
`make test_compiler` checks compiler regressions. From this directory:

```sh
npm test
npm run test:editor
```

`npm test` compiles TypeScript and tests the grammar with VS Code's TextMate and
Oniguruma libraries. `test:editor` opens an isolated VS Code test window and
verifies activation, hover, definitions, outline, unsaved import diagnostics,
server restart, scope/member completion, unsaved type changes and signature help.
Set `VSCODE_EXECUTABLE_PATH` to use an existing VS Code executable;
otherwise the test harness downloads a test copy. Build the server before running
the editor test. Its workspace and user data are isolated temporary directories.

