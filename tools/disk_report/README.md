# OXOS disk report

Console app (`XK-1103`, `make -C kernel disk_report`) that reads the hard disk and writes `OXOS_disk_report.zip` for diagnosing a disk OXOS does not
show in XODK Dash, its FTP server or elsewhere. It only reads: no sector, partition table or setting is changed.

Put the title folder (`build/tools/disk_report/xbox/`, or `OXOS_disk_report.iso` with `default.xbe` inside) on the console and start it. It probes the
disk and saves the ZIP to the first mounted drive it can write: `E:\OXOS_disk_report.zip`, `C:\OXOS_disk_report.zip`, the title's own folder (`D:`), then
`F:`, `G:`, `X:`, `Y:`, `Z:`. The screen shows `OXOS disk report`, `Saved <path>` (or an error in its place) and `Press A to exit`.

Attach `OXOS_disk_report.zip` to a GitHub issue. It contains:

- `report.txt`: kernel version, ATA IDENTIFY fields, XODK mounted drives and root listings, the kernel's `Partition0` to `Partition14` view, its answer to the
  partition table request dashboards send (device control 0xCAFEBABE), sector 0, MBR/GPT entries, `****PARTINFO****` tables at sector 0 / end-8 / last sector,
  OXOS layout inference, and for each candidate start the FATX superblock and both OXOS geometry checks (`DiskCheckFATXVolume`, `FATXMountVolume`) with the
  exact reason if one fails, plus root directory entry samples.
- Raw sectors: `identify.bin`, `sector_0000.bin` (MBR/PARTINFO), `sector_00000001..3`, `sector_last*.bin`, `sector_end_minus_8.bin`, GPT entry arrays,
  each kernel partition's first sector, each candidate start's first sector, and 4 KB FAT and root-directory samples for every FATX volume that checks out.
