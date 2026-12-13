# example_toast: a toast over the running title

Shows a toast when the title opens or creates a file listed in `[files]` of `example_toast.ini`: a title writing `savegame.dat` gets "Saving: savegame.dat"
at the top right for 3 seconds.

```ini
[files]
Saving = savegame.dat
Loading = level1.map
```

- **The toast:** `oxos_toast_enqueue` copies an `OXOS_TOAST` (text, place, seconds) into the kernel's queue and returns at once; it shows on the GPU's video
  overlay once the title has set its video mode. `oxos_toast("...")` is the short form (bottom centre or the user's `toast_location`,
  5 s); `oxos_on_toast` says when its toasts show and hide.
- **From a hook:** compare names and queue, nothing more. A full queue (`STATUS_DEVICE_BUSY`) skips the toast; `oxos_toast_enqueue_wait` waits, outside
  hooks only.
- **Data, read once:** `ExtensionStart` reads `[files]` (`oxos_ini_section`) and keeps the lines; a hook never reads the disk.

Build and install as [the SDK's README](../../README.md) says, with the SDK's `oxos_extensions.ini` and this folder's `example_toast.ini`.
