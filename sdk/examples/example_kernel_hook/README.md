# example_kernel_hook: a hook on a kernel function

Counts the files each title opens (only names ending in its `ending` setting, `.xmv` in `example_kernel_hook.ini`) and logs the count when the title ends:

```
[example_kernel_hook] Starting extension example_kernel_hook version 1.0.0.
[example_kernel_hook] NtOpenFile called 85 times.
[example_kernel_hook] Terminating extension example_kernel_hook version 1.0.0.
```

- **The hook:** `oxos_hook(NtOpenFile, My_NtOpenFile)` in `ExtensionStart` sends the title's `NtOpenFile` calls to `My_NtOpenFile` first. It has
  `NtOpenFile`'s arguments (`oxos_kernel.h`), counts with `InterlockedIncrement` (several threads may open files at once) and passes the call on with
  `oxos_next(NtOpenFile)`. Any kernel function in `oxos_kernel.h` is hooked the same way.
- **A setting in a hook:** `ending` is in memory from the moment the extension loads, so the hook may use it. A hook never reads data (`oxos_ini_section`
  reads the disk).

Build and install as [the SDK's README](../../README.md) says, with the SDK's `oxos_extensions.ini` and this folder's `example_kernel_hook.ini`.
