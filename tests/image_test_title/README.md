# Image test title
The simplest check that a console (or xemu) runs OXOS and a title: an nxdk title that decodes `D:\picture.jpg` (SDL3, libjpeg) and shows it with a status
panel. The panel and the front LED change every second, so a frozen console shows at a glance.
```sh
make -C kernel image_test              # -> build/tests/image_test_title/image_test.iso (fetches nxdk the first time)
make -C kernel run_image_test          # boots it in xemu with the release BIOS
make -C tests/image_test_title PICTURE=other.jpg   # another picture
```
- **The panel:** kernel version, seconds alive and frames per second, free memory, the picture's path (or why it failed).
- **Widescreen:** the picture is drawn 3/4 as wide, so it keeps its shape on a 16:9 TV.
- **For scripts:** the same state in RAM as `XkImageTest` (signature `XKIMGTS1`): seconds, frames, picture status (1 = shown), size, load time, free pages,
  widescreen.
- `picture.jpg` was contributed for this title (361x330, 39 KB).
