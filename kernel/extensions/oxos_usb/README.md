# oxos_usb: modern controllers in every title

Wired Xbox One / Series pads, wired Xbox 360 / XInput pads and PS5 pads (DualSense) work in every title (XDK, nxdk, XODK) as original Xbox controllers,
next to original controllers, in any mix on the four ports. Native support, no dongles: a simple Xbox controller plug to USB-A adapter (just wires,
[like this one](https://www.amazon.com/Mcbazel-Xbox-Converter-Adapter-Original-Console/dp/B076HHZ41Z)) plugs the pad into a controller port.
Design: [`spec/oxos_internal/50_modern_controllers.md`](../../../spec/oxos_internal/50_modern_controllers.md).

## Install
| File | On the console |
|---|---|
| `oxos_usb.xos` (`make -C kernel extensions`: `build/kernel/extensions/oxos_usb/`) | `C:\OXOS\extensions\oxos_usb.xos` |

In `C:\OXOS\oxos_extensions.ini` (the release ships it off):
```ini
[oxos_usb]
extension = oxos_usb.xos
enabled = yes
```

## Pads
| Pad | As | Notes |
|---|---|---|
| Original controller (any XID pad) | itself | its reports and rumble passed on as they are |
| Xbox One / Series, wired (GIP) | an original controller | A B X Y as they are; LB = WHITE, RB = BLACK; View = BACK, Menu = START; rumble |
| Xbox 360, wired, and pads and adapters in XInput mode | an original controller | A B X Y as they are; LB = WHITE, RB = BLACK; Back = BACK, Start = START; rumble; the LED quadrant shows the port |
| PS5 DualSense | an original controller | ✕ ○ □ △ = A B X Y; L1 = WHITE, R1 = BLACK; Create = BACK, Options = START; rumble; the light bar and player dots show the port |

The player is the port, as with original controllers. The light bar of a DualSense: port 1 green, 2 blue, 3 red, 4 white.

A pad plugged in while a title runs shows a toast with its port and type (`USB1: Xbox One`, `USB2: PS5`, `USB3: OG Xbox`, `USB4: Xbox 360`), and one
unplugged shows `USB1: Unplugged`. Pads already plugged in when the title starts show none.

## Memory units
A memory unit works in an original controller's slots or straight in a controller port, with the title's own driver, as without the extension. One plugged
in or pulled while a title runs shows a toast with its port (`USB1: Memory Unit`, `USB1: Unplugged`).

## Thanks
Roasted's [OG-AmpJack](https://github.com/Roasted-Codes/OG-AmpJack), the Xbox Series X controller driver for the original Xbox, showed how to start a wired
Xbox One / Series pad on the console; this extension's Series X support follows it.

## Limits
- Headsets in original controllers do not work while it is on; Xbox 360 wireless receivers are not supported.
- After a quick reboot (in-game reset) a wired Xbox One / Series pad can stay dark: press its Xbox button.
