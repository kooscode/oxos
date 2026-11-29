# example_title_event: a title event, the state page, and a kernel function

Logs each title's name once it is loaded, the title before it, and the title's greeting from `example_title_event.ini`. For the title its `led_title` setting
names (here the OXOS FTP server), it turns the front LED orange:

```
[example_title_event] Starting extension example_title_event version 1.0.0.
[example_title_event] "OXOS FTP server" is starting; the title before it was "Xbox Dashboard".
[example_title_event] "OXOS FTP server": Ready to copy files.
[example_title_event] "OXOS FTP server": the LED is orange.
[example_title_event] Terminating extension example_title_event version 1.0.0.
```

| Shows | How |
|---|---|
| A title event | `oxos_on_title_loaded(Example_TitleLoaded_Callback, last)` in `ExtensionStart`: called once the title is loaded, before it starts, with its ID, name and `last` as user data. `oxos_on_title_loading` and `oxos_on_title_exiting` work the same way. |
| A setting | `led_title`, at the top of the ini: in memory from the start, `oxos_setting("led_title")` |
| Data | a `[section]` per title with its `greeting`: the event reads only the running title's section (`oxos_ini_section`), so the file can list every title at no memory cost |
| The state page | `oxos_state()`: 4 KB kept until the next cold boot; here the last title's name |
| Event and run loop | the event notes the LED is wanted; `ExtensionRunLoop` turns it orange a second later (the kernel turns it green as the title starts) |
| Kernel functions | by name, as `oxos_kernel.h` declares them: `strcasecmp` compares the names, `HalWriteSMBusValue` sets the LED (the SMC at 0x20) |

Build and install as [the SDK's README](../../README.md) says, with the SDK's `oxos_extensions.ini` and this folder's `example_title_event.ini` (next to the
`.xos` in `C:\OXOS\extensions\`).
