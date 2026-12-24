# VM launch options

## Program image formats and loading

The new assembler defaults to TKYO objects, which are linker inputs and not
directly executable images. The standalone linker writes structured TKY v1 by
default, or headerless images with `--flatten`. Compiler 0.5.0 also defaults to
structured TKY v1. For raw-copy loading, `--flatten` writes a headerless linked
image, while `-f` preserves legacy source-order flat assembly and absolute origins.

**The VM does not have a default loader for the new structured format.** Loading
is software-defined. A format-aware loader must validate the header/directory,
copy each stored region to its recorded runtime address, zero-fill remaining
memory (including BSS), prepare the runtime state and enter the recorded entry
address. Permission fields are metadata; producing an image does not itself
install guest protection or a loader in the VM.

Existing raw-file and disk-transfer paths do not become structured loaders by
recognizing a `.tky` filename. Use an explicit flat image for a raw-copy boot path,
or implement/use software that understands the structured header. A flattened
image has no embedded base or entry; the environment must know both separately.
The older VM-specific executable prelude is not the new 36-byte TKY v1 header.

See the [binary specification](../linker/FORMAT.md),
[linker output rules](../linker/PIPELINE.md#8-write-the-image), and
[shared metadata-reader boundary](../shared/README.md).

## Launch and disk creation

```text
emu [-l] [-dc <disk-id> <size>] [program [load-address]]
emu [-l] [--disk-create <disk-id> <size>] [program [load-address]]
```

`-dc` and `--disk-create` create a zero-filled disk image at
`disks/disk<disk-id>.img`, relative to the working directory. The directory is
created if missing. IDs must be decimal integers from 0 through 255.

Sizes are nonnegative decimal integers with an optional lowercase suffix:

| Suffix | Unit |
| --- | --- |
| none or `b` | bytes |
| `mb` | 1,048,576 bytes (1024 × 1024) |
| `gb` | 1,073,741,824 bytes (1024 × 1024 × 1024) |

For example, `emu -dc 0 64mb` creates a 64 MiB image. Sizes must fit in a signed
64-bit file offset and are subject to filesystem limits. Existing images are
not overwritten; invalid arguments and filesystem errors return a nonzero exit
status.

The option may be repeated to create multiple disks. With no program argument,
disk creation exits without opening the VM shell. With a program argument, the
disks are created before the VM starts. `-l` enables logging as usual.

## VM shell

Entering the debug shell pauses the periodic timer interrupt source without
stopping the monotonic clock sampler. Returning with `c` resumes it with a fresh
full timer interval, so time spent debugging does not accumulate timer interrupts
or trigger catch-up ticks. Interrupts already pending before entry are preserved.
The timer worker is retained while paused; a timer that was already paused is not
resumed by the debugger. CPU pacing is independently rebased on debugger exit.

Disk creation is also available in the VM shell, without needing `vm_init`:

```text
disk_create 0 64mb
```

`disk_create <disk-id> <size>` uses the same validation, units, directory and
existing-image protection as the launch options. The shell stays open after
creation or errors. Images created after `vm_init` are discovered on the next
VM initialization.

### Disk image transfers

```text
disk_write <disk-id> <byte-offset|sN> <file.tky>
disk_read <disk-id> <byte-offset|sN> <byte-count|sN> <address>
```

`sN` means N sectors, with 512 bytes per sector and zero-based LBA addressing.
For example, `s2` is sector 2 (byte offset 1024); as a read count, `s2` means
1024 bytes. Plain numbers mean bytes. Numbers accept decimal or `0x` hexadecimal.
Disk IDs range from 0 to 255 and select `disks/disk<disk-id>.img`.

`disk_write` copies the entire file verbatim using standard C file I/O; it does
not interpret or strip executable headers. It works before `vm_init` and keeps
the existing disk size and all bytes outside the write range unchanged.
`disk_read` copies bytes into initialized VM RAM or framebuffer memory without
changing registers or the PC. Destination ranges must fit completely within one
writable memory region; ROM destinations are rejected. Both commands reject
out-of-bounds disk ranges before transferring data. A busy disk controller must
finish its pending operation first. Host I/O failures are reported; an interrupted
transfer may have copied only part of the data.

```text
disk_create 0 64mb
disk_write 0 s2 program.tky
vm_init 1048576
disk_read 0 s2 s4 0x1000
disk_read 0 1024 32 0x2000
```

The transfers use `fread`/`fwrite` directly, without CPU I/O ports or interrupt
handshakes. Filesystem path casing is preserved.

Run the headless transfer regression checks with `mingw32-make test_vm_disk_shell`
on Windows or `make test_vm_disk_shell` on Linux.

Run the disk-creation CLI regression checks against a built emulator with:

```text
python vm/tests/disk_create_tests.py bin/windows/release/emu.exe
```
