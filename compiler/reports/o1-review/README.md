# O1 optimization review implementation and measurements

The review's scalar, register, control-flow and frame improvements are implemented
as general compiler transformations. The reference image shrank from **321 to
185 bytes**, and its hot loop fell from **11 to 5 instructions per pixel**. A
bounded, disjoint array fill generates a four-instruction indexed loop. The
arbitrary mutable framebuffer pointer retains its reload because the source does
not establish that framebuffer stores cannot overwrite the pointer itself.

## Changes

1. **Typed assembly outputs.** The parser records exact register-to-object MOV
   outputs, their widths and raw BP/SP dependencies. O1 can capture up to three
   straight-line, complete scalar outputs from A/B/C register aliases or SI/DI.
   Captures preserve narrow unsigned zero extension and signed extension. They
   remain immediately after the opaque assembly barrier. Escaping objects,
   partial stores, labels, raw frame access and unsupported register outputs keep
   their memory representation. Interrupts and other opaque instructions keep
   conservative register and memory effects.
2. **Scalar promotion beside assembly.** Assembly pins the objects it references;
   unrelated nonescaping locals can be promoted. The dimensions, their product,
   and the outgoing argument in the reference require no local or temporary
   slots. Assembly captures are validated by the IR verifier.
3. **Register copies and instruction selection.** Canonical integer casts to
   32-bit types share a physical register when the complete copy group's live
   ranges permit it. Loads can write their assigned register directly. Address
   bases prefer SI where appropriate, and an adjacent pointer load can feed the
   memory operand's base directly. Single computed arguments can be pushed from
   EAX. No same-family narrow widening is deleted as a full-width self-copy.
4. **Postfix updates and loop layout.** Pure increments can move after the last
   dependent use of the old value, allowing phi/input coalescing. Simple loops
   rotate around an explicit zero-trip guard, cloning only integer condition
   instructions. Live-outs or unsupported header effects retain the old shape.
   Unconditional phi copies and eligible entering-edge copies execute inline,
   removing forwarding jumps and allowing fall-through to the epilogue.
5. **Conservative memory LICM.** A simple loop can hoist an ordinary global load
   after proving all stores stay within distinct objects. Unsigned and signed
   nonwrapping rotated inductions supply bounded index ranges. Unknown pointer
   stores, explicit address placements, interrupt-containing modules and other
   unknown effects prevent this load transformation. It does not specialize a
   mutable pointer from its initializer or infer non-aliasing from CLI.
6. **Frames and cost model.** Reduced clobber sets select individual saves for the
   fill function. Compiler-only, balanced leaves with no assembly or calls can
   use a 44-byte bulk block without the saved-SP word or segment patches. Their
   epilogue raises SP only to the bottom of that live block. Functions with
   opaque effects retain legacy segment behavior and saved-SP cleanup. The
   allocation cost model includes the compact and conservative bulk strategies;
   bulk offsets are centralized in frame-layout metadata.

Existing scalar DCE, DSE, copy propagation, SSA promotion, liveness and the prior
inlining policy remain in use. These changes extend that pipeline rather than
specializing function names, framebuffer constants or screen dimensions.

## Reference comparison

The following rows were measured using the locally saved compiler executables.
Each compiler builds the same source. Image bytes refer to the unmodified
reference program; instruction counts include a deterministic BIOS fixture and
test entry wrapper for a 1,024-pixel fill.

| Compiler snapshot | Image bytes | Guest instructions for 1,024 pixels |
| --- | ---: | ---: |
| O0 before review | 430 | 17,501 |
| Original O1 | 417 | 15,453 |
| Bulk-save O1 | 374 | 11,356 |
| Phase 3 O1 | 402 | 15,456 |
| Phase 4 O1 | 374 | 11,356 |
| O1 immediately before review | 321 | 11,339 |
| O0 after review | 430 | 17,501 |
| O1 after review | **185** | **5,181** |

For 640 by 480 pixels, the previous O1 compiler executes **3,379,275** guest
instructions and the new compiler executes **1,536,061**. These are instruction
counts, not host-time speedups. Relative to the immediate O1 baseline, the image
is 42.37% smaller and this execution uses 54.54% fewer guest instructions.

| Complete 640 by 480 execution metric | Previous O1 | New O1 |
| --- | ---: | ---: |
| Decoded guest instructions | 3,379,275 | 1,536,061 |
| Production VM cycle counter | 19,046,848 | 11,059,503 |
| Explicit memory-operand reads | 614,411 | 614,405 |
| Explicit memory-operand writes | 307,217 | 307,207 |
| Framebuffer stores | 307,200 | 307,200 |

The cycle counter is the production CPU counter with wall-clock pacing disabled.
Operand traffic excludes instruction fetch and implicit stack transfers. The
remaining two reads per pixel are intentional: the mutable pointer and the
stack-argument comparison are still read in the loop.

| Reference frame metric | Previous O1 | New O1 |
| --- | ---: | ---: |
| Main local and temporary bytes | 28 | 0 |
| Main complete frame below BP | 76 | 48 |
| Fill complete frame below BP | 48 | 8 |
| Fill preserved working registers | Bulk block | EEX and SI |

The new fill loop deliberately retains both the mutable pointer load and the
stack-argument comparison selected by the target cost model:

```asm
mov si, dword[TKY_G1_fb]
mov dword[si + eex * 4], 4294967295
inc eex
cmp eex, dword[bp + 8]
jb TKY_F1_B1
```

A fixed, bounded array with a disjoint color object instead generates:

```asm
mov dword[TKY_G2_pixels + eex * 4], efx
inc eex
cmp eex, 32
jb TKY_F0_B1
```

The indexed loop already meets the four-instruction target. A pointer/count
rewrite is not required to improve its instruction count. The supplied revised
assembly's unconditional removal of main's segment patches is intentionally not
applied: its BIOS interrupt remains opaque under the existing ABI. EAX remains
caller-clobbered, so the fill routine need not save EAX for its void return.

## Broader comparison

All 29 existing benchmark fixtures execute correctly, with no guest instruction
count regressions against the immediate O1 baseline. Their combined instruction
count falls from 49,197 to 44,548 and their combined image size falls from 7,828
to 6,854 bytes. These totals describe this fixture set, not an application-wide
speedup. [general-comparison.json](general-comparison.json) contains the sources,
individual results, compiler hashes and O0 identity checks.

| Existing project input | Previous O1 image bytes | New O1 image bytes |
| --- | ---: | ---: |
| BIOS | 25,372 | 22,775 |
| Cipher | 1,974 | 1,673 |
| Sort | 819 | 731 |
| Complete-program example | 1,145 | 1,130 |

These project rows measure assembled size only. Their O0 images match the saved
compiler byte for byte.

## Validation and reproduction

- Compiler, frame-layout, optimizer and lowering unit checks pass with strict
  warnings enabled, including dedicated review regression tests.
- The production assembler/VM integration suite and differential O0/O1 suite
  cover calls, recursion, spills, packed objects, signedness, widths, floating
  behavior, phi cycles and register preservation.
- The framebuffer harness checks counts 0, 1, 2, 17, 1,024 and 307,200. It traces
  every framebuffer operand write and verifies exact ascending addresses,
  32-bit width, white values, count and the untouched trailing guard.
- The BIOS fixture uses INT 1, verifies AH=3, supplies deterministic random upper
  register halves, and changes DS/SS. Final segment state, callee-saved working
  registers, BP and SP are checked. Interrupt scratch canaries run at every
  instruction boundary. A compact bulk leaf also passes the stack canary test.
- Scalar cases cover overlapping AL/AH outputs, signed captures, widening,
  captures spilled across a later assembly barrier, three outputs, SI/DI,
  conservative segment outputs, an aliasing framebuffer pointer and zero trips.
- O0 reference bytecode is identical to the saved compiler's O0 output. The
  broader benchmark also checks O0 identity for its fixtures and project inputs.

Build and run the dedicated unit checks with `mingw32-make test_o1_review`. Build
the production framebuffer tracer with `mingw32-make build_store_trace_vm`, then
run:

```powershell
python compiler/regressions/white_screen_review.py `
  --compiler bin/windows/release/tkyc.exe `
  --runner bin/windows/debug/store_trace_vm.exe `
  --baseline bin/white-screen-review-baseline/tkyc.exe `
  --output compiler/reports/o1-review
```

[comparison.json](comparison.json) contains exact compiler hashes, per-run
measurements, frame sizes and bytecode hashes. It also records the historical
snapshot identities. [iteration-7.asm](iteration-7.asm) is the resulting reference
assembly. Historical executables are local benchmark inputs under the ignored
build directory; they are not bundled with the source changes.
