# Linker script language

Supply a script with `tkld -c layout.ld inputs... -o program.tky` or `--config`.
This is a small C-like layout language, not a full implementation of GNU ld
scripts. Input objects still come from the command line; selectors do not load
additional files from disk. See [PIPELINE.md](./PIPELINE.md) for resolution and
placement stages and [README.md](./README.md) for build/CLI commands.

## Defaults and explicit overrides

```text
base          = 0x10000
entry         = object-designated symbol, otherwise lowest executable address
input order   = command-line order
section order = .code -> .data -> .rodata -> user sections -> .bss
```

Omitted settings retain these defaults. User-defined allocated sections are
grouped by exact name in first-appearance order. Missing sections are skipped.
Input metadata is consumed separately and is not placed as program memory.

```c
base = 0x10000;
entry = start_;          // Explicit symbol; must resolve
```

Alternatively, use `entry = 0x10100;`. Do not repeat `entry` or specify both forms.
An explicit script entry overrides an object designation. Explicitly writing
`entry = start_;` makes a missing definition an error; `start_` has no implicit
role. Without a script entry, use the object-designated entry, or otherwise the
lowest address containing executable stored bytes. Base and entry are independent;
fallback follows actual placement, not a fixed address. Multiple object entry
designations are rejected even when a script overrides their value.
The chosen entry must be inside executable stored bytes.

Top-level settings are `base` and `entry`; other names are declared in `symbols`.
Assignments and selectors end with semicolons. `//` and `/* */` comments are
supported. `#` comments, includes, MEMORY/PHDRS commands and other GNU ld language
features have not been implemented.

## Ordered output sections

```c
sections {
    .code align(16) {
        "boot.tkyo"(.code);
        *(.code, .code.*);
    }
    .rodata align(4);
    .data at(0x20000) align(4) {
        "globals.tkyo"(.data);
        *(.data);
    }
    others;
    . = 0x30000;
    .bss;
}
```

This block replaces the default ordering; only one sections block is permitted.
Order is determined by the statements, not alphabetically. A shorthand `.data;`
selects all remaining exact-name `.data` sections. An empty section body has the
same default selector. Input-family names such as `.code.function` only join
`.code` when selected by an explicit pattern, as above.

Output names begin with a dot. The output inherits type and permissions from its
inputs. Incompatible types/permissions cannot be combined; assigning a different
output name does not override permissions. Configure those in assembly using
[section attributes](../assembler/OBJECTS.md#attributes-and-alignment).

### Input selectors and within-section ordering

```c
.code {
    "startup.tkyo"(.code);
    "kernel.tkyo"(.code);
    *(.code);
}
```

Contributions are appended in selector order. Within each selector, matching
objects follow command-line order and matching sections follow their directory
order. Each input section is consumed at most once: the catch-all does not repeat
startup/kernel bytes. A later match of an already-selected section is skipped.

- `*` selects all supplied objects.
- Quoted filenames identify supplied inputs, not imports.
- `*` and `?` patterns are supported in file and section selectors.
- Multiple section patterns are comma-separated inside parentheses.
- A bare filename is matched against basenames; an explicit literal filename
  must identify exactly one input. Missing or ambiguous inputs are errors.
- Path selectors are resolved relative to the config file. Use forward slashes
  in quoted paths, or escape backslashes as in a C-like string.
- Pattern matching is case-sensitive.
- An absent input section or an empty wildcard match is allowed.

`others;` collects sections left after **all explicit rules**, including rules
written later in the script. Its output groups are inserted where `others` appears.
There may be only one `others`. Remaining allocated sections are errors when no
rule captures them; none are silently discarded. If a named output rule only
selects some `.code` contributions, explicitly select the rest in that rule or
give them a different output name: `others` cannot create a second `.code` output.

## Cursor assignment and scoped placement

`.` is the automatic runtime placement cursor, initially the base:

```c
. = 0x10000;          // Explicit address
. = heap_start;      // Resolved global/linker symbol
. = .data;           // Start of output .data, equivalent to addr(.data)
. = endof(.data);    // First address after .data
. = . + 0x100;       // Advance by 256
```

Cursor assignments normally occur in the sections block. Without a sections
block, standalone cursor assignments precede the implicit default layout.
An individual output section's brace body contains input selectors, not arbitrary
cursor statements; use separate output definitions for separately placed groups.

A normally placed output section starts at the aligned cursor and advances it by
the section's complete memory size. `at(expression)` places one output at an
explicit runtime address **without changing the outer cursor**. It does not mean a
file offset, and it does not release the pinned memory for later reuse.

Assuming the indicated sections exist and have the stated sizes:

```c
sections {
    . = 0x10000;
    .code;                  // Size 0x200: cursor becomes 0x10200
    .special at(0x20000);    // Size 0x80: cursor stays 0x10200
    .data;                  // Size 0x100: starts at 0x10200
    . = 0x30000;
    .bss;                   // Starts at 0x30000
}
```

Moving backward is allowed when allocations remain disjoint. All pinned and
automatic regions participate in overlap and address-space checks. There is no
implicit skipping past an overlapping `at()` region; move `.` explicitly when
needed. A cursor jump between output sections leaves a runtime gap, not an
allocated named section. The structured writer need not store that gap, while
`--flatten` fills it with zeros.

`align(N)` requires a positive power of two and cannot weaken the inputs'
alignment. The effective output alignment is at least the maximum input
alignment. Each input contribution is independently aligned within its output.
Explicitly misaligned `at()` values are errors; they are not silently rounded.
Default padding is zero. `at` and `align` may appear in either order, at most once
each on a definition.

## Expressions and section queries

Supported expressions include parentheses, unary `+ - ~ !`, arithmetic `+ - * / %`,
shifts `<< >>`, bitwise `& ^ |`, comparisons `== != < <= > >=`, and short-circuit
logical `&& ||`, with conventional C precedence. Literals are decimal, `0x` hex
or `0b` binary; literals must fit unsigned 32-bit. Placement arithmetic uses wider
checked intermediates. Addresses, alignments and final absolute symbol values
must fit their required ranges. Division by zero, invalid shifts and overflow
are errors.

```c
addr(.data)      // Starting runtime address
sizeof(.data)    // Memory size, including inter-contribution padding
endof(.data)     // addr(.data) + sizeof(.data)
```

A bare section name means its start. These refer to output sections, not input
file positions. Queries for a section omitted because no input matched it are
errors. Forward dependencies can resolve through placement passes; cyclic or
unresolvable dependencies fail rather than choosing an arbitrary address.

## Absolute linker symbols and assertions

```c
symbols {
    stack_top = 0x40000;
    heap_start = endof(.bss);
}
assert(endof(.bss) <= stack_top, "Program overlaps the stack");
```

These are global absolute linker values. They can satisfy `extern` imports and
may depend on finalized section addresses. They allocate no storage and do not
move an existing definition. Duplicate script symbols and conflicts with object
global definitions are errors. Unresolved and cyclic values are diagnosed.

Assertions are checked after placement. A false condition reports the supplied
message. References to `.` in post-placement evaluation describe the final
automatic cursor; use section queries for explicit region boundaries.

To place an individual function or variable, emit it in a dedicated input section:

```c
.fast_code at(0x18000) {
    "math.tkyo"(.code.fast_multiply);
}
```

The linker moves those bytes and their symbols together. It never changes a
defined symbol's value without accounting for its containing contribution. An
object `org` is not a replacement for a script placement rule.

## Output mode is independent of script syntax

The same placement and relocation result drives structured and flattened output:

```sh
tkld -c layout.ld a.tkyo b.tkyo -o program.tky
tkld -c layout.ld a.tkyo b.tkyo --flatten -o program.bin
```

Structured files record runtime addresses in their load directory. A flattened
file writes bytes at `runtime_address - lowest_allocated_address`, retaining gaps,
alignment and zero-filled BSS. `at()` can make physical address order differ from
declaration order; blind concatenation would invalidate relocations. Neither
format automatically provides a VM loader or a program startup convention.

## Segmented expressions

Default linking uses independent CS/DS cursors beginning at offset 16. Executable
outputs select CS and other allocated outputs select DS. Explicit `base` initializes
both cursors; in --absolute mode it retains its historical single-origin meaning.
A cursor assignment applies to the current group, or selects the group of a
qualified expression. `at` and alignment operate within the output's group.

```c
sections { .code; .data; .rodata; .bss; }
symbols {
    stack_top = 0x10000 @ .data;
    heap_start = endof(.bss);
}
assert(heap_start < stack_top, "Data overlaps the stack");
```

`@` is a lowest-precedence binary qualifier: its RHS must name an allocated output
section. It attaches that section's CS/DS identity without adding its offset.
Address values inherit their group through integer additions/subtractions, masks,
and shifts. Same-group address subtraction yields an integer. Cross-group
comparisons/arithmetic and retagging into another group are rejected. Pure
integers (including sizeof) have no segment tag. In --absolute mode qualification
validates the section but retains ordinary absolute arithmetic.
