# 60. Deliberate differences from the stock kernel

What OXOS does differently from the stock kernels on purpose, in one list (2026-12-11). Nothing here is new behaviour: each row names a difference, the
reason for it, and the spec that holds the details. The list was put together after OXOS was compared with the stock kernels export by export and area by
area; a later comparison finds these differences again, and this list says they are meant.

## 1. The rule the choices follow
User, 2026-12-11: OXOS is its own kernel, not a copy of the stock one.
- **A stock behaviour is taken** where a title or a tool can see it and may depend on it (an answer, an address, an on-disk format), where it makes OXOS
  faster, or where it keeps data safe.
- **A refusal or a limit of the stock kernel is not taken for its own sake** (a date, a name, an argument, a file or a medium that OXOS can serve stays
  served), and neither is sameness that nothing can observe.
- **A difference no title is known to meet** is written down as a known limitation and fixed when a title meets it.
- **Every byte that stays in memory while a title runs counts** (`make -C kernel test_memory` holds the page count titles get): a stock behaviour that
  costs titles a page needs a title that needs it.

## 2. Where differences are written down
| Where | What |
|---|---|
| This spec | the differences by design, by area |
| `kernel/README.md`, "Known deviations from the stock kernel" | the short list for a reader of the source, with the known limitations and smaller implementation notes this spec does not repeat |
| `tests/conformance_title/expected_differences.txt` | every kernel call whose answer differs from the one recorded on a stock 4627 kernel, one line each; `make -C kernel test_conformance` fails when a listed call no longer differs or an unlisted one does |
| The "Ours" and "Our implementation" paragraphs of the `spec/stock` specs | what OXOS does in place of the behaviour described there |

## 3. What the image holds and what it lets run
| Difference | Why | Details |
|---|---|---|
| `XePublicKeyData` is an open key with public exponent 1, and an XBE header's signature is not verified | the image carries no executable-signing key; OXOS starts unsigned XBEs | spec/stock/05 §4, §8 |
| A section whose digest does not match is loaded all the same; the mismatches are only counted | homebrew images carry no valid digests | spec/stock/05 §8 |
| The region and media checks are made only by a build with `RETAIL_MEDIA_POLICY=1`, which no release is | titles of any region start from any medium | spec/stock/05 §4 |
| An EEPROM whose security section authenticates with none of the keys the image knows does not stop the boot: the disk key stays zero, the region "all regions" | the image carries no EEPROM key, only the key states it tries in turn; stopping would lock out a console it cannot authenticate | spec/stock/01 §5, spec/stock/05 §8 |
| `XboxKrnlVersion` is a build number of OXOS's own (9000 in a development build), or what the `reported_kernel_version` setting says | not a number another BIOS reports; tools that patch a kernel by its build number must not take OXOS for one they know | spec 56 |
| With `[compatibility]` `allow_broken_xbe = yes` an XBE whose file is cut short is started, with zeros where its data is missing; off as shipped, where it is refused as on the stock kernel | the user's setting: a console owner may want a damaged file to run | spec/stock/05 §7 |
| OXOS's own exports sit at ordinals 367 to 445 | the retail kernels' table ends at 366; a title built for a debug kernel, which has exports at 374-378, would get OXOS's: a known limitation | spec 34 §9.1 |

## 4. Boot and hardware
| Difference | Why | Details |
|---|---|---|
| A reset goes through the SMC first and through port 0xCF9 only 2 s later, at any IRQL | one warm reboot in ten came up with the boot's hardware settings undone on a 1.4 console | spec 22 §7 |
| SMBus transactions are polled with interrupts off and can be made at any IRQL; SMC events are served in a DPC | a caller that preempted a transaction half-way overwrote its registers; a thread for the events cost titles the pages of its stack | spec/stock/12 §1, §4 |
| IRQL masks the interrupt controller at once, not lazily; IRQ 8 and IRQ 11 stay masked | an implementation choice no title sees; the SMBus is polled and the clock chip's interrupt is not used | spec/stock/06 §1 |
| Without an AV pack the boot goes on, without its screens | the File Manager, netboot and the debugger are used that way | spec 32, spec 39 |
| Without a DVD drive the console boots, with an empty drive | a console without a drive should still work | spec 08 |
| The AC'97 codec is left in its power-on reset at a cold boot | the stock bring-up silenced the boot video and a dashboard on test consoles | spec 46 §2 |
| A quick reboot stops the APU when a title left it running | left running, it could leave every later title without sound until a power-off | spec 46 §3a |
| The serial port's chip is looked for only by a `SERIAL=1` build | the port is a build option | spec 03 |
| `KdDebuggerEnabled` is 0 and `KdDebuggerNotPresent` 1 whatever the hardware, and 1 and 0 while gdb is attached | OXOS has no kernel debugger of the stock kind for a title's break paths to reach; with gdb there is one | spec 51 §6.5 |
| On 128 MB the upper 64 MB are used as the development-kit kernel uses them | titles get the memory | spec/stock/09 §10 |
| The two empty USB control endpoints for a title with an early USB library are given only to a controller record that names the first controller's registers, and not while an extension stands in for that controller | the stock step writes through whatever its caller's context holds; a virtual controller is not the hardware they are for | spec/stock/32 §1.3 |

## 5. Video
| Difference | Why | Details |
|---|---|---|
| Macrovision stays off: encoder options 1 and 0x0A do nothing | its encoder values were not taken | spec 02 §3 |
| The Focus encoder is driven by the 5838 tables and steps on every Focus console | the later revision of the two | spec 02 §3a, spec/stock/19 §4 |
| Every wait has a limit: the GPU going idle, a retrace, the saved display's move (100 ms) | a wait for ever freezes a console that a limit lets go on | spec/stock/28 §9 |
| The saved display is moved to 0x61000 and up, not to 0x3D000 | in OXOS that address holds the title's own image by then | spec/stock/28 §9 |
| An AV pack put back gets its picture whenever the kernel holds a display mode | a console whose cable was pulled should show again | spec/stock/35 §11 |
| OXOS's own screens show on a VGA pack on a PAL console | no picture there otherwise | spec 02 §7 |

## 6. Memory
| Difference | Why | Details |
|---|---|---|
| The three reservation-tree entries of `MmGlobalData` point at an empty tree | OXOS keeps reservations in a list, which a tool would misread as a tree | spec/stock/09 §9 |
| `MmSetAddressProtect` leaves pages that are not present alone, `MmLockUnlockBufferPages` counts present pages only, `MmIsAddressValid` has no self-map corner | the safer side of three edge cases | spec/stock/09 §8, spec/stock/27 §4 |
| A debugger's memory comes out of the title's | the cost is measured and accepted; the debugger is off as shipped | spec 34 §8.1, spec 52 §10 |
| The thread switch frame also saves ebp, ebx, esi and edi | an internal choice no title sees | spec/stock/07 |

## 7. Objects, I/O and file systems
| Difference | Why | Details |
|---|---|---|
| A link to a folder keeps the target as text and opens names through the device again, not through a file object kept open | simpler; a folder deleted after the link was made is not seen as delete-pending | spec/stock/26 §5.1 |
| The file system cache's exports are for PASSIVE_LEVEL | the cache waits on an event while a block is read | `kernel/src/filesystems/cache.cpp` |
| FATX and exFAT: one lock for every volume, held across a transfer; a transfer the stock kernel would leave pending is finished before the call returns | simpler, and recorded as OXOS's own | spec/stock/04b |
| Query classes basic, standard, extended attributes, name and all are answered for a file | OXOS's own code uses them, and nothing is refused that can be served | the conformance list, `io.query_information.classes` |
| File times outside 2000 to 2127 are stored as the first or the last time an entry holds; names with `+ , ; =` and every byte from 0x7F up are legal | nothing is refused that can be served | spec/stock/04b §1, §2 |
| A search template with a `*` in its middle (`*abc*`) lists the names that fit | nothing is refused that can be served | spec/stock/04b §2 |
| FATX and exFAT: a doubled or longer run of separators inside a path is taken as one, whatever is open, where the reference accepts one doubled separator while the folders before it are open | a title's save path depends on it; nothing is refused that can be served | spec/stock/04b §1 |
| UDF: deleted and parent entries are not listed | hidden on purpose | spec/stock/04d §2 |
| Packet commands to the DVD drive are polled; sector reads go by DMA | bulk data goes by DMA already | spec/stock/04c §1 |
| SCSI pass-through: only an input shorter than the structure and an output buffer of 1 to 17 bytes are refused; an odd length or buffer, a Length field other than 0x2C, more than 128 KB and a short transfer are served | nothing is refused that can be served | spec/stock/04c §1.1 |
| A disc in the tray starts at power-on only when the setting asks for it | a setting, off as shipped | spec 36 §2 |
| Power-off waits for the file system's requests in progress | in place of the stock kernel's must-complete count | spec 58 |
| FATX and exFAT order their writes so that a power cut leaves at worst unowned clusters or a file under two names; a rename with replace writes the renamed file's entry over the replaced one before that file's clusters are freed, where the stock kernel deletes the replaced file first | keeps data safe: the name never names nothing | spec 07 §2.0d |

## 8. Debugging
| Difference | Why | Details |
|---|---|---|
| The debugger speaks gdb's protocol, not the stock kernel debugger's nor the debug monitor's (TCP 731), and hosts no debug monitor | gdb covers the debugging; the PC tools of the development kit are not a goal | spec 41 §2, spec 52 §12 |
| On a release kernel the debugger is not there between two titles | an extension lives for one title; a `GDB=1` kernel debugs the rest | spec 51 §3.3, §7 |
| Files go through the console's FTP server, not through the debugger | a stopped console cannot serve files | spec 52 §7 |
| The debug services have no access control | off as shipped; a password is an open point | spec 52 §12 |
| Without a debugger the kernel's breakpoint exports (`DbgBreakPoint`, `DbgBreakPointWithStatus`), `RtlAssert` and `RtlRip` return, and the title goes on | the user's choice, 2026-12-11: a title keeps running | spec 51 §6.5 |
| Where the development kit's debug kernel differs from a retail kernel, OXOS follows the retail one: the debug kernel's exports 7 and 11 are not exported, and an XBE with a second import directory is refused | titles are built for retail kernels | spec/stock/05 §4 |

## 9. The second-stage loader
| Difference | Why | Details |
|---|---|---|
| The memory interface and the GPU clock are checked and put right before the pad calibration | on some cold boots the GPU ignored the boot's register writes | spec 27 |
| One pad-calibration table for the 1.0 to 1.5 consoles | one method per image | spec 15 |

## 10. Not decided
One difference the conformance list records is neither by design nor closed: no title is known to need it, and it costs about 200 bytes that stay in
memory.
| Difference | Conformance list |
|---|---|
| A region released is reused by the next reservation that fits, where the stock kernel places the next ones above the last | `mm.virtual.placement` |
