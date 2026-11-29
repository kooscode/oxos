# oxos_isonator
Makes game folders that dashboards list and start, from images of your own discs or extracted game folders. Python 3.8+, standard library only.
```
Halo 2/
    Halo 2.iso       the disc image (Halo 2.1.iso + Halo 2.2.iso with --split)
    default.xbe      the launcher: OXOS's ISO launcher with the game's title ID, name, regions, ratings and artwork
```
Dashboards show the game itself (name, artwork, saves). Starting it mounts the image as the console's disc through the virtual disc device (`\Device\CdRom1`,
NKPatcher's interface, request layout of [Hermes](https://github.com/Team-Resurgent/Hermes); spec
[oxos_internal/16](../../spec/oxos_internal/16_virtual_discs.md)), so the folder works on any BIOS that has that device.

## Usage
```
make -C kernel iso_launcher                                        # once: the launcher template

tools/oxos_isonator/oxos_isonator.py "extracted/Halo 2" -o games     # an extracted game: XISO + launcher in games/Halo 2/
tools/oxos_isonator/oxos_isonator.py "games/Halo 2/Halo 2.iso"       # an image you have: the launcher next to it
tools/oxos_isonator/oxos_isonator.py games/                          # every game folder or image in games/
tools/oxos_isonator/oxos_isonator.py xiso/ --own-folder              # loose images: one folder each
tools/oxos_isonator/oxos_isonator.py --info xiso/                    # what each image holds
```

| Option | Does |
|---|---|
| `-o DIR` | where games built from folders go (default: here) |
| `--split` | cuts an image over 4 GB into `NAME.1.iso` + `NAME.2.iso`, for FATX (in place, no second copy) |
| `--own-folder` | moves each image into its own folder (every game needs one) |
| `--name NAME` | folder and image name for a game built from a folder |
| `--title TEXT` | the name dashboards show |
| `--verify` | reads a built image back and compares every file |
| `--force` | replaces a `default.xbe` that is not one of this tool's launchers |
| `--launcher XBE` | another launcher build as the template |
| `--info` | prints each image's kind, size, title and artwork only |

## Notes
- **Reads:** XISO and full disc dumps, whole or split. CCI: the console reads those; `tools/mkcci` makes them.
- **Writes:** the smallest XISO of the game (XDVDFS, only its files).
- **A folder** whose `default.xbe` is the game is built as a game; one without (or with only a launcher) is a folder of images.
- **Names:** on FATX, folder and image names of 42 characters or fewer.
- **Safe to run again:** it replaces only its own launchers (any build), never a game's `default.xbe` without `--force`.
- **The launcher** shows text only when something is wrong (no image, a failed mount).
