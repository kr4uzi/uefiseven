# Starting Windows 7 on firmware that withholds page zero

Some firmware does not let anybody allocate the first 4 KiB of memory, see
[page-zero.md](page-zero.md). The Windows 7 boot manager then stops with
`0xc0000225`, with or without UefiSeven. This note says why, what UefiSeven
does about it, and which change it makes to the boot configuration of Windows
if the user agrees.

Windows then starts, but without a picture, because UefiSeven still cannot
provide the INT 10h handler. See [Limits](#limits).

## Cause

The boot manager and `winload.efi` contain the same library. It allocates the
lowest page that the firmware's memory map lists as free. Firmware built from
EDK II `edk2-stable202508` or later lists page zero as free but refuses to
allocate it. The library gives up at that point.

Windows has a setting for a lowest address, `avoidlowmemory`. Both programs
have to know it, and each gets it in its own way:

| Program | Gets `avoidlowmemory` from | If it is missing |
|---|---|---|
| boot manager | its load options, before it opens any file | `0xc0000225` |
| `winload.efi` and the other programs that the boot manager starts | the file with the boot configuration, `\EFI\Microsoft\Boot\BCD` | `0xc0000017` |

## What UefiSeven does

If page zero cannot be allocated and no handler is kept, the boot manager gets
these load options:

```
AVOIDLOWMEMORY=4096 BCDOBJECT={9dea862c-5cdd-4e70-acc1-f32b344d4795}
```

The GUID is that of the boot manager in the boot configuration. It is the only
part that the boot manager uses of the load options in Windows' own boot entry.
UefiSeven has never passed those on. If the firmware hands out page zero, the
boot manager gets no load options, as before.

If the memory map lists page zero as free, UefiSeven also reads `BCD`:

| `BCD` | UefiSeven |
|---|---|
| has the setting, at least `0x1000` | starts Windows |
| does not have it, or a lower value | asks whether it may change the file |
| is missing, cannot be read or written, or is not understood | explains why, and offers to shut down or continue |
| was being changed when the power failed | restores it first, see [below](#if-something-fails-on-the-way) |

- If the memory map lists the page as in use, Windows stays away from it and
  needs no setting. UefiSeven does not open `BCD` then, nor on firmware that
  hands out the page.
- `boot_configuration_change=allow` in `UefiSeven.ini` is the permission in
  advance. `page_zero_refused=continue` is not: it skips another prompt.
- The file is checked at every start, because Windows replaces it, see
  [Installing Windows](#installing-windows).

## The change, and how to undo it

UefiSeven does what this command does in a running Windows:

```
bcdedit /set {globalsettings} avoidlowmemory 0x1000
```

For the file of a Windows that is not running, for example on a USB drive, add
`/store` and the path of the file after `bcdedit`.

UefiSeven first copies the file to `BCD.UefiSeven.bak` in the same folder and
replaces an older copy. The copy stays. To undo the change, do one of these.
Windows then no longer starts on such firmware.

- In Windows, run `bcdedit /deletevalue {globalsettings} avoidlowmemory` as an
  administrator.
- Replace `BCD` with the copy, for example from a UEFI shell. Later changes to
  the boot configuration are lost.

The setting does no harm on other firmware. WinPE started with it there too.

## Working assumption: the format of the file

`BCD` is a registry hive. Microsoft has not published that format. UefiSeven
relies on this:

> The registry hive format of the BCD store, as far as UefiSeven reads and
> writes it, is stable and as described here.

An offset counts from byte 4096 of the file and leads to a cell. A cell starts
with its size, which is negative while it is in use.

| Structure | What UefiSeven relies on |
|---|---|
| header, 4 KiB | signature `regf`, version 1.3, two equal sequence numbers, root key, length of all bins, checksum: XOR of the first 127 words of 32 bits, with 0 and `0xFFFFFFFF` replaced by 1 and `0xFFFFFFFE` |
| bin, a multiple of 4 KiB | signature `hbin`, its own offset and size |
| key `nk` | ASCII name, parent, subkeys, values, security cell |
| subkey list `lf` | sorted by the uppercase name, each entry with the first four characters of the name |
| value `vk` | name `Element`, type `REG_BINARY`, a number of 8 bytes in its own cell or of 2 to 4 bytes in place of the offset |
| security `sk` | number of keys that use it |

The setting is the value `Element` of the key
`\Objects\{7ea2e1ac-2e61-4728-aaa3-896d9d0a9f0e}\Elements\1500000e`. UefiSeven
refuses a file larger than 16 MiB and everything that differs from the table,
also other list types and versions. It looks only at the cells on the way to
the setting, not at the rest.

This is the evidence:

- **All files examined have this format.** They come from the Windows 7 AIK,
  the WinPE 3.1 image and the template of Windows 7, from `bcdedit`, `bcdboot`
  and `bcdedit /export`, and from an installation after each phase of Setup
  and in hibernation.
- **Windows 7 accepts the result.** WinPE 3.1 starts with it, using the boot
  manager 6.1.7601.27515. An installed Windows loaded, changed and exported a
  file with a setting from a prototype of this code, which wrote the short form
  of the number.
- **What the boot manager tolerates** was measured with damaged files:

| Damage | Result |
|---|---|
| wrong checksum, or unequal sequence numbers | `0xc000014c` |
| subkey list not sorted, or wrong first characters in an entry | hangs without a message |
| new bin written, but not yet the header or the key | as without the setting, `0xc0000017` |
| old list not marked as free, or use count of the security cell too low | starts |

Files made by a later Windows, which can be on a computer with several
versions, have not been tried. UefiSeven leaves a file alone if it does not
understand it.

## If something fails on the way

UefiSeven then restores the file by itself. It shows a message about a damaged
file only if that fails too.

The change is prepared in memory and checked with the same reader before
anything is written. Each step is flushed to the medium before the next. An
empty file, `BCD.UefiSeven.unfinished`, marks a change that is under way:

| | Step | If the power fails during or after it, the next start finds |
|---|---|---|
| 1 | write the copy `BCD.UefiSeven.bak` and compare it | `BCD` untouched. The copy may be incomplete, but without the mark nobody uses it, and the next change replaces it. |
| 2 | create the mark | `BCD` untouched. If the mark is there, it is deleted. |
| 3 | change `BCD` in up to five writes, see below | the mark and a complete copy. `BCD` is restored from it. |
| 4 | read `BCD` and compare it | the mark and a complete change. Only the mark is deleted. |
| 5 | delete the mark | the setting. Windows starts. |

To restore is to write the copy over `BCD`, cut `BCD` to its old length, compare
it, and delete the mark. If the power fails during that, the mark is still
there and the next start does it again. Then UefiSeven goes on as if nothing had
happened, and asks about the change again.

If a step fails while UefiSeven is running:

- **Steps 1 and 2:** `BCD` has not been touched. An incomplete copy is deleted.
- **Steps 3 and 4:** UefiSeven restores `BCD` at once. It takes the contents
  from memory and not from the copy, because a drive that has just failed then
  has less to do. Both were compared in step 1. No more space on the drive is
  needed. The user is told the reason, and that the file is as it was before.
- **Step 5** does no harm. The next start deletes the mark.
- **The restoring itself:** UefiSeven shows the file, the copy and the reason.
  The mark stays, so that every start tries again. If somebody replaces `BCD` by
  the copy or creates a new one, the next start accepts that.

### When a copy is not restored

A copy alone does not say that something was interrupted. It stays after every
successful change, and Windows changes `BCD` later. So without the mark,
UefiSeven restores nothing. If `BCD` is damaged then, the message names the
copy, and the user decides.

Even with the mark, UefiSeven leaves `BCD` alone if it has the intact header of
another write. Windows can have changed it in the meantime if the disk was
started in another computer, or somebody has repaired it. This is a second
working assumption:

> Whoever writes the boot configuration counts the sequence numbers in the
> header up or stores another time there.

This was so for all files examined. UefiSeven changes neither.

A rename would not do as the mark. The driver of EDK II removes the old name
before it writes the new one, and the UEFI specification does not let a file
replace another one in that way. Nor can an incomplete copy be told from a
complete one by its contents, since the unwritten part can hold an older copy.

### The order within step 3

Somebody can start the disk in a computer whose firmware hands out page zero.
UefiSeven does not look for the mark there. Hence Windows accepts the file
after each of these writes:

1. a new bin of 4 KiB behind the last one, with the key, its value and the
   longer subkey list
2. the header with the new length and checksum
3. the use count of the security cell, raised by one
4. the key `Elements`, which then points to the new list. From here on the
   setting is there.
5. the size of the old list, which marks it as free

A value that is too low is overwritten in place, in one write.

### What remains

- **The file system itself.** The copy is on the same volume. If a power failure
  destroys a sector of the directory or of the allocation table, the copy can
  be lost as well. That a medium writes a sector completely or not at all is
  therefore still an assumption, but no longer for the contents of `BCD`.
- **The order of writes.** A medium that reports a flush too early can have
  changed `BCD` before the mark exists.
- **The comparison** reads through the firmware's driver, which can answer from
  its own buffer.
- **Only the next start of UefiSeven on such firmware repairs the file.** A
  half-written sector would stop Windows on any other computer.

## Results of 1 January 2027

QEMU 11.1, WinPE 3.1 x64 and Debian OVMF 2026.11, which refuses page zero:

| Case | Result |
|---|---|
| **E** | `BCD` is changed, the copy equals the original, and WinPE runs without a picture |
| next start | no question about `BCD`, WinPE runs |
| `page_zero_refused=continue` and `boot_configuration_change=allow` | no prompt at all, the same change |
| the setting is there, but 0 | changed to `0x1000`, WinPE runs |
| **C** instead of **E** | `BCD` is not changed, Windows stops with `0xc0000017` |
| `BCD` missing, write-protected or with unequal sequence numbers, or no space for the copy | UefiSeven names the file and the reason. `BCD` is not changed, and no incomplete copy stays. |
| page zero also made inaccessible by a test program | as with **E** |

The same with a change that was interrupted or fails, on 2 January 2027. The
files were prepared on the disk, and QEMU reported the write errors.

| Case | Result |
|---|---|
| mark, complete copy, `BCD` cut off or written in part | restored without a message, then the usual question. After **E** WinPE runs. |
| the same with both settings for an installation without a user | no prompt, WinPE runs |
| mark, complete copy, complete change | the mark is deleted, no question, WinPE runs |
| mark, `BCD` written later | the mark is deleted, `BCD` is left alone |
| copy cut off, with or without the mark, `BCD` intact | the copy is not used, the usual question |
| no mark, `BCD` cut off, an old copy | nothing is written, the message names the copy |
| one write error in `BCD`, or no space for the new bin | restored at once, the message gives the reason |
| every write to the start of `BCD` fails, or `BCD` is write-protected when it has to be restored | the message that `BCD` may be damaged, the mark stays |
| next start after such write errors, with a drive that works again | as with the mark above |

With the firmware bundled with QEMU, which hands out the page, `BCD` is not
opened and the boot manager gets no load options. If a test program holds the
page there, it gets them, `BCD` is not opened, and WinPE runs without a picture.

## Installing Windows

Found with an installation of a customised Windows 7 x64 image in QEMU:

- Setup creates a new `BCD` on the target disk in its first phase, without the
  setting. So UefiSeven asks again at the first start from disk. Without
  somebody at the screen, the copy of UefiSeven on the target disk needs
  `page_zero_refused=continue` and `boot_configuration_change=allow`.
- Later phases of Setup, normal starts and hibernation kept the setting.
- `bcdboot` removes it, and also replaces `bootmgfw.efi`, and so UefiSeven.

## Limits

- **No picture.** Windows needs a display driver made for the graphics card, or
  a helper program inside Windows as in
  [pull request 4](https://github.com/kr4uzi/uefiseven/pull/4). Until then it
  can be reached only in other ways, such as the network.
- A boot entry that does not inherit from `{globalsettings}` does not get the
  setting. Those of Setup and `bcdboot` do inherit. The setting on a single
  entry works too, but UefiSeven does not look for it and asks.
- **BitLocker** may ask for the recovery key after a change of the boot
  configuration.
- **Not tested:** physical hardware, a real power failure, FAT drivers other
  than that of EDK II, BitLocker, Startup Repair, servicing updates, network
  boot, and an installation from original Microsoft media.

## Tests

`tests/100_unit/test_boot_configuration.c` runs as part of `tests/100_unit/run.sh`. It
builds its own files, because those of Windows are Microsoft's. A second,
independent reader checks the complete file after every step. The test also
covers:

- one or two errors at any step, and a drive that takes no more writes
- a power failure at any step, and another one while the file is restored. What
  was being written is then old, new, half of each, or garbage.
- an old copy, a copy that is not complete, and files that somebody else has
  written since
- each reason to refuse a file
- 200,000 files with random damage

Real files can be given to the program as arguments. It does not write to them.
For fuzzing with libFuzzer, build it with `clang` and the options in
`tests/100_unit/run.sh`, but with `-DFUZZ -fsanitize=fuzzer` instead of `-Werror`.
On 2 January 2027, 41.7 million runs found nothing.

## Sources

- Maxim Suhanov, *Windows registry file format specification*,
  <https://github.com/msuhanov/regf>. All fields were compared with the files
  listed above.
- Microsoft, *BcdLibraryElementTypes*, `0x1500000E`: "a minimum physical
  address to use in the boot environment",
  <https://learn.microsoft.com/en-us/previous-versions/windows/desktop/bcd/bcdlibraryelementtypes>.
- Microsoft, *BCDEdit /set*, on BitLocker,
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/bcdedit--set>.
- The load options and the order of allocations come from the boot manager
  itself: disassembly, and a log of its calls to the firmware. Microsoft does
  not document them.
