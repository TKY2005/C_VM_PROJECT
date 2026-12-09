# VM launch options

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

The same operation is available in the VM shell, without needing `vm_init`:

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
