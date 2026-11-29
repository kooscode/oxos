# statedump: machine-state probe
`statedump.h` prints the CPU, chipset and GPU state a kernel leaves behind, one `sd ...` line each: control registers, descriptor tables, safe MSRs, PCI
configuration, NV2A registers, PIC, ACPI, page directory. Header-only, no kernel imports.

- **OXOS:** `make STATEDUMP=1`; the lines go to the serial port at the end of start-up. Only PCI functions that exist are probed (a missing one, e.g. 0:0.1,
  hangs a console).
- **A reference kernel:** link it as a small blob at a free address, put it into the image, call it at the end of start-up.

Compare two dumps line by line (the first comparison: spec/stock/01 §4.1).
