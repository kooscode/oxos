# 31. The upload server: a dashboard from a browser (OXOS's own)

Status: implemented 2026-11-08. Code: `shared/network/` (the network card and a small IPv4 stack; in shared/ since 2026-11-28), started by
`kernel/src/network/` with the kernel's memory, MAC address and clock, `kernel/src/webserver/` (the HTTP server and its page),
`kernel/src/user_interface/file_manager_screen.cpp` (its screen), `shared/network/network_card.h` (the network card's registers and bring-up, shared with
the 2BL's netboot), `kernel/src/titles/title_loader.cpp` (when it runs).

The OXOS File Manager: the kernel serves a web page on the local network, and any browser uploads files and folders to the disk, creates and deletes folders and
files, and launches an XBE. A console without a dashboard, such as one whose disk OXOS has just formatted (spec/oxos_internal/30), gets one without a PC tool.

## 1. When it runs
On a cold boot with X pressed during the boot splash or on the "No Dashboard Found" screen (spec/oxos_internal/32), until an XBE is launched. When the network
card does not start (no PCI device), the title is chosen as usual. Until 2026-11-08 it also ran by itself where the kernel would stop with "No Dashboard Found";
that screen now waits for X.

## 2. The network
- **The card:** the MCPX's NVIDIA Ethernet controller, polled (no interrupts), with the same bring-up as the 2BL's netboot (`shared/network/network_card.h`). 64
  receive and 32 transmit descriptors in one uncached page (the card and the processor both change them); the frame buffers in ordinary cached memory (the
  MCPX's DMA keeps the cache coherent; with uncached buffers every byte the stack read went to RAM, and uploads ran at 2.7 MB/s instead of 11.8). Its MAC
  address is the console's, EEPROM factory setting 0x101, so the server gets the address the console's titles get from DHCP.
- **IPv4** with ARP (answers requests for our address; a reply goes to the MAC address the request came from), ICMP echo (ping), UDP for DHCP, and TCP. No
  fragments, no IP options, no routing beyond answering the sender.
- **DHCP:** DISCOVER, OFFER, REQUEST, ACK; no lease renewal (the server runs for minutes, not days). No answer within 30 s: the netboot address (`NETBOOT_IP`,
  192.168.1.222 by default), as the FTP server does. The link is checked continuously: "Connect a network cable" until it is up.
- **TCP**, as a server on port 80 only: up to 4 connections, each with its own receive (64 KB) and send (64 KB) buffers. In-order data only (a segment past a
  gap is dropped and the expected one asked for again with a duplicate ACK). One ACK per connection after each batch of received frames, not one per segment (a
  window is some 45 segments; an ACK each queued behind the card's transmit ring). The receive window is the free space of the connection's buffer, at most
  65535 (no window scaling), so a sender never has more in flight than the receive ring holds; when it has grown by two segments since the last segment we sent,
  a window update goes out at once. What we send is kept until acknowledged and sent again from the oldest unacknowledged byte after 1 s without an ACK (up to 8
  times, then the connection is reset). MSS 1460, or less when the peer asks. Connections idle for 30 s are reset; after our FIN, a connection ends when both
  FINs are acknowledged, or 2 s after ours.

## 3. HTTP
HTTP/1.1, one request per connection (`Connection: close`). Paths use the FTP server's form: `/C`, `/E`, `/F`, `/X`, `/Y`, `/Z` for the drives
(spec/oxos_internal/05 §2 on exFAT, the partitions on FATX), then folders, separated by `/`.

| Request | Answer |
|---|---|
| `GET /` | the page (§4) |
| `GET /api/disk` | the disk as JSON: `{"fs":"exFAT","bytes":2000398934016}`; `fs` is `FATX`, `exFAT`, or `none` (a PC disk without an exFAT volume, spec/oxos_internal/05) |
| `GET /api/list?path=/E/Apps` | the folder's entries as JSON: `[{"name":"default.xbe","dir":false,"size":123}, ...]` |
| `PUT /api/file?path=/E/Apps/x/default.xbe` | the request body becomes that file; missing folders on the way are created; `201` |
| `PUT /api/folder?path=/E/Apps/new` | creates that folder (and missing folders on the way); `201`; one that exists: `409` |
| `POST /api/rename?path=/E/Apps/old&name=new` | renames that file or folder in its folder (`FileRenameInformation`); `200`. A name in use: `409`; a drive (FATX) or top-level folder (exFAT): `403` ("Cannot rename E:\\ (a drive)" or "Cannot rename /E (a top-level folder)"); a name FATX does not allow: `400` |
| `DELETE /api/file?path=/E/Apps/old.bin` | deletes that file, or that folder when it is empty (`NtDeleteFile`); `200`. A folder with anything in it: `409`, nothing deleted, unless the request has `&recursive=yes` (since 2026-12-28): then the folder goes with everything in it, the deepest folders first; an item that cannot be deleted ends it with `500`, naming the item, and what went before it stays deleted. A drive or top-level folder (`/E`): `403` ("Cannot delete E:\\ (a drive)", or "/E (a top-level folder)" on exFAT) |
| `POST /api/launch?path=/E/Apps/x/default.xbe` | `200`, then the server stops and the kernel starts that XBE as a title |
| `POST /api/reboot` | `200` "Rebooting", then a cold reboot once the reply is out (the page's REBOOT button, added 2026-12-12) |
| `POST /api/format?confirm=250059350016` | formats the whole disk as exFAT (`oxos_disk_format`, spec/oxos_internal/30 §2), whatever it holds; `200`, then a cold reboot (the old layout refuses writes until the next boot). `confirm=` is the disk's size in bytes, as `/api/disk` reports it (since 2026-12-12; `confirm=yes` before): without it or with another number, `400` and nothing formatted; a failed format: `500` with its status, nothing rebooted |

Paths are percent-decoded; `..`, empty parts and characters FATX does not allow are refused (`400`). A file system error answers `500` with the NT status.
Uploads stream: the body goes to the disk as it arrives, in 128 KB writes; `Expect: 100-continue` (curl's large uploads) is answered. `GET /api/list?path=/`
lists the drives that open.

## 4. The page
One HTML page with a small script, served from the kernel image, titled "OXOS File Manager". Its header adds the disk's file system and size from `/api/disk`,
e.g. `OXOS File Manager [exFAT, 2.0 TB]` (decimal units, as disk makers state them). Below it, one button for each drive or top-level folder that
`/api/list?path=/` returns: on a FATX disk the label is `Drives:` and the buttons read `C:` `E:` ...; on an exFAT disk, which has one volume and no drives, the
label is `Folders:` and the buttons read `/C` `/E` ... (spec/oxos_internal/05 §2). Paths are shown the same way, on the page and in the server's messages and
status line: `E:\Apps\x.xbe` on a FATX disk (partitions), `/E/Apps/x.xbe` on an exFAT disk (folders off the volume's root); requests always use the `/E/...`
form. Then the current folder (a path, the folder's entries; folders open, an `.xbe` has a Launch button, every file and folder but `..` and the drives has
Rename (asks for the new name) and Delete (asks first, and a second time for a folder with anything in it: "WARNING: ... is not empty. Everything in it will be deleted. Are you sure?"); the `..` row has New Folder, which asks for the name), and "Upload:" with "Files" (several at once)
and "Folder" (the browser sends every file with its path inside the folder: a whole dashboard in one go). Files go one at a time with `PUT` and a progress
line. The page's message line shows the server's own reply text for every request (it names the path), never the path a second time. A disk with no drive
or top-level folder to list shows "Please Format Disk!" instead of opening `E:`.
Above the title, on an orange bar of their own with a line under it, a blue "REBOOT" button (`/api/reboot`) and a red "Format Disk" button of the same
size. "Format Disk" opens the page's own centred dialog (a browser's prompt cannot be centred):
"!! WARNING !!", "!! THIS WILL ERASE YOUR ENTIRE DISK !!", then `Type "2.0 TB" to format as exFAT:` with the disk's size as the header shows it, a box, OK
and Cancel. A size typed wrong keeps the dialog open with "Size typed incorrectly"; Cancel closes it with "Please Format Disk!"; the right size sends
`/api/format` with the size in bytes (added 2026-12-11: a disk the boot took for neither blank nor foreign, e.g. a new one with leftover data in the sectors
the blank check reads, shows as FATX with no partitions to write to).

## 5. The screen
The OXOS File Manager's screen: spec/oxos_internal/32 §5. Its status line shows the network's state, then the last upload, create, delete or launch.

## 6. Memory
The network stack, the server and its page are boot-only (spec/oxos_internal/18; about 15 KB of code and data): they run before the first title and are freed
when it starts (15 pages on the debug kit), so titles lose no memory. The resident kernel grows by the upload screen and the hooks only (about 1.8 KB, no new
page). Their buffers (the card's rings and frame buffers, the connections' and the requests' buffers, about 1.3 MB) are allocated when the server starts and
freed before the title starts; the network card is stopped first, so it does no DMA into memory the title gets. Ending the splash early (the format countdown,
the upload screen: `boot_splash::StopSplash`) keeps the boot-only pages; the title start (`boot_splash::EndSplash`) frees them.

## 7. Safety
While the screen is up, anyone on the local network can write to the disk and start code, as with the FTP server (no log-in). The screen says so: it only
appears when the console has nothing else to run, and it ends when a title starts.

## 8. Checks
- `make test_upload` (xemu, NAT network with a forwarded port): a blank disk is formatted at once (marker 0), no dashboard, the server starts; the page, the
  drive list, a 300 KB upload into a new folder listed with its size and read back byte for byte from the disk image afterwards, `..` refused, a folder with a
  file in it not deleted (`409`), the file then the empty folder deleted, a tree of folders and files deleted with `recursive=yes` and the folder beside it kept, a drive not deleted (`403`), a folder created (`201`) and not created twice (`409`), a
  file renamed but not onto a name in use (`409`), a folder renamed with its files, a drive not renamed (`403`), the FTP server's XBE uploaded and launched (the
  kernel runs it from `E:\app`). Format Disk (2026-12-12): a 16 GB disk with junk in sector 0 (`--junk`) is taken for FATX and refuses an upload; `/api/format`
  without `confirm=`, with `confirm=yes` or with another disk's size is refused (`400`), a GET too (`405`); with the disk's size, `200`, the reboot, the page
  again on an exFAT disk (GPT, the folders, a clean volume) that takes a 300 KB upload, read back byte for byte from the disk image afterwards.
- Console (2026-12-11): a new disk that showed as `[FATX, ...]` with every upload failing was formatted with Format Disk, came back as exFAT, and has taken a
  dashboard and 2-5 GB disc images since.
- `make test_format`: the three blank or foreign disks end in the upload server (no link in those runs), the boot-only pages kept.
- Console (debug kit, 2026-11-08): the new 2BL netboots; after deleting all partitions the disk is formatted at boot and the server answers at its DHCP address
  with the page and the drives; uploads at 11.8 MB/s (network only, a drive that does not exist) and 10.9 MB/s to the disk (50 MB in 4.8 s); the FTP server's
  XBE uploaded and launched from the page's API, 15 boot-only pages freed as it started, and the 50 MB file read back over FTP intact (SHA-256).
