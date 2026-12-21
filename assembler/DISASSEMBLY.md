# Disassembly and listing style

Structured segmented listings identify CS/DS address spaces and preserve separate code/data interpretation when offsets coincide. Object metadata displays SEGOFF32 or ABS32 according to the relocation type. Raw segmented binaries need external layout information and are not auto-detected as segmented.


```sh
tkasm -d program.tkyo -o listing.txt
tkasm -d program.tky -o listing.txt
tkasm -d --base 0x2800 program.bin -o listing.txt
```

Input format is detected from magic, not the filename. TKYO objects, structured
TKY executables and headerless flat images are supported. Output can also be given
as the second positional filename. `--base` is only valid for flat input.

## File header

```text
Disassembled by TKY assembler V2.0.0
file type: TKY executable
file version: V1.0
file size: 170 bytes
entry point: 0x00010000
```

The size is the actual input file size in decimal bytes. File type is `TKYO object`,
`TKY executable`, or `flat image`. TKYO v2 objects display `V2.0`; legacy objects
and structured executables display `V1.0`.
Flat files have no encoded version, so their version is `N/A`. Only structured
executables have an `entry point` line. The first line uses the assembler's current
version, which is separate from the binary-format version.

Object headers additionally print `object entry symbol: boot`, resolving the
object-local entry index through the symbol table's name field. Without an entry
(including all v1 objects), the line is `object entry symbol: none`. Invalid entry
indices or definitions are rejected before opening the destination listing.

## Section and symbol headings

```text
section .code <0x00010000>
<start_ @ 0x00010000>
      <start_ + 0x00000000>:      xor eex, eex    0x28 0x48 0x44
```

Section headings use `section .name <0xXXXXXXXX>`. Heading addresses mean:

- Executable: the load region's runtime address.
- Flat image: its requested or inferred runtime base, under the synthetic `.flat`.
- Object: the section's file offset, not an invented final runtime address.
  NOBITS has no payload and has file offset zero.

Symbol headings use `<symbol @ 0xXXXXXXXX>`. Their address is the section heading
address plus the symbol's section-relative value, following the same address
interpretation as the section. For object memory-only symbols this is a displayed
offset, not a promise of a file byte or a future guest address.

Instruction rows use `<current_symbol + 0xXXXXXXXX>:`. The offset is measured from
the most recently displayed symbol, not from the section beginning or file start.
It restarts at every symbol. For co-located aliases, the innermost displayed alias
is current. Unlabeled code falls back to the section name and section-relative
offsets. Data/metadata rows retain `.section + 0xXXXXXXXX:` without parentheses.

## Indentation and columns

Six spaces form one indentation level:

```text
<append_string @ 0x00010159>
      <append_string_loop @ 0x00010159>
            <append_string_loop + 0x00000000>:      mov al, byte[si]      0x02 0x61 0xF0 0xBA
            <append_string_loop + 0x00000004>:      cmp al, 0x0          0x2C 0xC0 0xF0 0x00
```

The addresses above are illustrative. Function/entry/call-target labels form roots;
local block labels are nested beneath them, and instruction rows appear one level
deeper than their labels. Local sibling labels do not cause an ever-growing
indentation staircase. A new function resets indentation. Consecutive aliases at
one address nest in display order, with a recognized root before its local aliases.

Source indentation is not stored in either format. Nesting is inferred from
symbol kinds/bindings, call targets and label order. Flat images also use inferred
function labels. The disassembler cannot reproduce unavailable source whitespace.

Instruction text appears before the hexadecimal bytes. Symbol-relative address
columns and instruction text are padded separately so differing symbol names and
mnemonic lengths remain aligned within the same indentation level. Data and
metadata text do not widen instruction columns.

## Data, strings and reservations

Data is rendered once, not followed by a second individual-byte dump:

```text
<pass_prefix @ 0x00010200>
      .rodata + 0x00000000:      defb "Pass #", 0x00
<array @ 0x00010300>
      .data + 0x00000000:      defdw 0x001E8480, 0x00000064, 0x00000032, 0x000000FA, 0x00000082, 0x000001F4
      .data + 0x00000018:      defdw 0x000000C8, 0x0000157C
```

Numeric data has **at most six elements per row**. Labels, type hints and string
boundaries can end a row earlier. Byte, word and dword widths use 2, 4 and 8
hexadecimal digits. Memory access widths provide hints; alignment and range length
provide fallback inference. Signedness, floating-point intent and original source
types are not generally recoverable.

Printable ASCII and valid printable UTF-8 runs are quoted. Quotes, backslashes,
tabs and line endings are escaped; recognized null terminators are printed as
`0x00`. Long strings are split into bounded chunks without splitting a UTF-8
character. String inference describes the stored bytes; assembly source string
directives may encode individual code points according to their element width.

Memory-only storage is shown without invented file bytes:

```text
section .bss <0x00010400>
<buffer @ 0x00010400>
      .bss + 0x00000000:      resb 0x00000100 ; zero-initialized, no file bytes
```

## What each format preserves

Objects retain actual names and section attributes. Relocation operands show the
referenced name and signed addend, e.g. `call helper` or `defdw buffer + 0xC`, instead
of treating a provisional address as final. `.symtab`, `.strtab` and `.reloc` are
rendered as metadata, never as executable instructions. Object data symbols also
protect explicitly labeled inline tables inside executable sections.

The executable load directory stores attributes and addresses, not original names.
Names are inferred as `.code`, `.data`, `.rodata`, `.bss` or `.section`, with `_1`,
`_2`, etc. for repeated kinds. These are display names, not recovered source names.
The entry is labeled `entry`; other original function/variable names are absent.
Data types and unlabeled inline data remain heuristic where metadata is absent.

Flat images retain reachable-code analysis, control-flow-based base inference and
linear-island discovery. The inferred/requested base remains visible in the section
heading and symbol addresses, while instruction offsets are symbol-relative. An
explicit `--base` is useful when inference is ambiguous. No file version, entry
metadata, section permissions or original names are invented for a flat image.

Malformed structured metadata is rejected, as are input/output aliases. Validation
and listing construction precede opening the destination, so a malformed input
does not truncate an existing listing. This is a human-readable diagnostic format,
not a guarantee of reassemblable source or exact recovery of original data types.

Run `make test_disassembler` (or `mingw32-make test_disassembler` on Windows).
