# Debug serial port (OXOS addition)

Not part of the reference: a retail 4627 kernel never programs a SuperIO, and has no serial output. Debug kernels and some modded BIOSes do. This spec describes
our own, opt-in debug output for bringing OXOS up on hardware.
Sources: the public SMSC LPC47M15x/LPC47M192 configuration-port conventions (as implemented by xemu's `lpc47m157` device and Team-Resurgent/Modxo's `superio`
module), and the standard 16550 UART register set.

## 1. Hardware it works with
- **XboxDev serial-usb-adapter:** an LPC47M192 SuperIO plus a USB-serial chip on the LPC header.
- **Modxo (RP2040 on the LPC header):** emulates an LPC47M152 at 0x2E and a 16550 at 0x3F8, bridged to the Pico's USB serial port (no baud rate). The SuperIO
  reads as absent (0xFF) while no terminal has the USB port open, so the terminal must be open before power-on.
- **xemu:** `-device lpc47m157 -serial file:PATH` (or any QEMU chardev). Not present unless asked for.
- Without any of these, LPC I/O reads return 0xFF: the port is reported absent and nothing is written.

## 2. Bring-up (hardware::InitSerial, first thing in KiSystemStartup, cold and quick boots)
1. SuperIO configuration port 0x2E (index) / 0x2F (data): write 0x55 to enter configuration mode.
2. Presence: global register 0x26 (configuration port address, low byte) must read 0x2E. Otherwise write 0xAA and stop: no serial port.
3. Logical device 4 (serial port 1): register 0x07 = 4; base address 0x60/0x61 = 0x03F8; interrupt 0x70 = 0, no line (2026-11-29; it was 4, COM1's usual
   line); activate 0x30 = 1. The port is polled and needs no interrupt, and IRQ 4 is the network card's: in xemu the UART model drives its line low at every
   access and xemu does not combine the sources of a shared line, so each log line could drop the card's pending level-triggered interrupt for good (the
   network stopped receiving during disk work, found by XODK's tests with xemu's traces).
4. Write 0xAA to leave configuration mode.
5. UART at 0x3F8: LCR = 0x80 (divisor latch), DLL = 1, DLM = 0 (115200 baud), LCR = 0x03 (8N1), FCR = 0x07 (FIFOs on and cleared), MCR = 0x03 (DTR, RTS), IER =
   0 (polled).
6. LSR (0x3FD) must not read 0xFF; otherwise the port is reported absent.

## 3. Output
- Polled: wait for LSR bit 5 (transmit holding register empty), then write the byte to 0x3F8. `\n` is sent as `\r\n`.
- Each line is written with interrupts disabled, so lines from different threads and interrupt levels never mix. At 115200 baud a 100-character line keeps
  interrupts off for about 9 ms (the PIT tick is latched, so no tick is lost, only delayed). Modxo and xemu have no baud-rate delay.
- A byte that is not accepted within about 100 ms disables the port for the rest of the boot (a stuck or removed adapter must not hang the kernel).

## 4. What is sent
Every line comes from one logger, `diagnostics::LogLine` (`kernel/src/diagnostics/serial_log.cpp`), which writes it to its in-memory copy (spec/stock/13) and
here; the UART driver (`kernel/src/hardware/chipset/serial.cpp`) only sends bytes.
- A banner at each boot (cold or quick), then each start-up step of KiSystemStartup: the kernel's own lines (`XK_SERIAL`).
- Everything passed to DbgPrint or OutputDebugString (titles').
- Kernel extensions' `oxos_log` lines with the serial target (spec/oxos_internal/34 §5.1).
- Title loads: the image path and the loader's status.
- Fatal paths: unexpected CPU exceptions (vector, error code, EIP), bug checks (code and four parameters), and fatal errors reported through the fatal-error
  screen (code).

## 5. Builds
- `SERIAL=1` compiles it in (`XK_DEBUG_SERIAL`). On by default in the self-test build (`make`, `make test`) and the troubleshooting builds (`make
  run_trace_basic`, `make run_trace_full`); off in release builds, where it would cost resident memory.
- `make run_trace_basic` and `make run_trace_full` start xemu with the SuperIO and prints the serial output in the terminal.
- `make test` checks the serial log of the self-test phase.

## 6. Boot status on the front LED (every build)
First implemented 2026-10-22, for consoles without a serial adapter or network. The LED is the SMC's (SMBus 0x20): register 0x08 is the sequence (bits 7–4 red,
3–0 green, one bit per quarter of the cycle), 0x07 = 1 custom mode.

| Stage | Pattern | Set by |
|---|---|---|
| the 2BL, after the SMC challenge | 0x03, slow green blink | `kernel/boot/bl.cpp` |
| NETBOOT=1 2BL, waiting for the link and the network (spec/oxos_internal/09) | 0xFF, solid orange | `kernel/boot/bl.cpp` |
| the kernel, from the end of HAL phase 0 to the title launch (cold and quick boots) | 0x0A, fast green blink | `KiSystemStartup` |
| the title (dashboard or game) entered | 0x0F, solid green | the title launcher |
| fatal error | 0xE1, red / green (the reference's) | `user_interface::ShowFatalError` |

- A normal boot only blinks green, then goes steady green: orange looked like a fault to users (2026-10-30; until then the 2BL blinked orange, 0xAA, and the
  kernel alternated green / orange, 0x5F).
- Flashing red / green is the console's error signal (the SMC's own and the reference's fatal error), so no boot stage uses it. Solid orange stays for the
  developers' netboot images.
- A stage that never ends shows where a boot stops: the slow blink means the kernel never started (inflate or entry), the fast blink that it stopped before the
  title launch (the serial log tells where).

### 6a. A double fault or NMI on the POST port (every build, 2026-11-06)
The double-fault and NMI tasks write 0xDF or 0xD2 to port 0x80, then the interrupted eip (4 bytes, low byte first) and bytes 1-3 of its esp. A POST display or
the Modxo's bus log (its last eight I/O writes) then shows where a release kernel stopped, which otherwise leaves only the CMOS record that a serial build
prints at the next boot.

## 7. Network log (removed 2026-10-28)
From 2026-10-22 to 2026-10-28 `NETLOG=1` builds also sent the serial log as UDP broadcasts (port 5140), with a heartbeat thread, an on-screen copy over the
splash, a log file on E: once a title took the NIC, and hardware-breakpoint single-stepping driven from `netboot.py`. It was written for consoles without a
serial port. The Modxo rig now carries COM1 (and POST codes) over USB, so the serial log covers every console we test on, and the network log was removed: on
hardware its kernels hung the quick reboot into a title (every image launch stopped at `HalReturnToFirmware(2)`, while the same code built with only the serial
log ran the title). Netboot (spec 09) is unaffected: it is the 2BL's own NIC code, not the log.

The interrupt-storm detector stays in serial builds: more than 5000 interrupts of one line in one clock tick logs `*** interrupt storm on IRQ n` and masks the
line.

## 8. Open questions (hardware)
- Whether the MCPX forwards LPC I/O cycles for 0x2E and 0x3F8 to the LPC header without any set-up on a retail board (modded BIOSes that use the adapter report
  that it works; confirm on our first hardware boot).
