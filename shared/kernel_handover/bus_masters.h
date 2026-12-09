// The bus masters stopped before another kernel takes over memory: what a quick reboot stops (the kernel's KiQuickRebootQuiesce, spec/stock/29 §2), and what
// oxos_loader.xbe stops before it gives the console to OXOS (spec/oxos_internal/55 §4): the PICs masked, the USB host controllers reset, the AC'97 outputs
// stopped, the GPU's interrupts off, the network card reset. Interrupts must be off. The registers are reached at their physical addresses: the kernel maps
// them so; the loader maps the 4 MB window at 0xFEC00000 first (the NV2A's at 0xFD000000 is mapped by every kernel). Stall waits a number of microseconds
// (KeStallExecutionProcessor). Header-only and always inlined, so the kernel's quick reboot keeps its code where it was.
#pragma once

#include <c_library.h>

namespace oxos::kernel_handover {

inline void WritePort8(uint16_t Port, uint8_t Value) {
    __asm__ volatile("outb %0, %1" ::"a"(Value), "Nd"(Port));
}

template <typename STALL> [[gnu::always_inline]] inline void StopBusMasters(STALL Stall) {
    WritePort8(0x21, 0xFF); // mask both PICs
    WritePort8(0xA1, 0xFF);
    // The IDE bus master is left running, as the reference leaves it (spec/stock/29 §2): the drive finishes the command in flight (at most 128 KB, a few ms)
    // and the restarted kernel sends the disk nothing. Stopping it here cut a transfer short and left the drive holding the rest of a read, which the next
    // boot's IDENTIFY then read as the drive's identity (a launch during a download, 2026-11-25).
    // OHCI host controller resets (USB 0 and 1). A controller leaves its reset in USBSUSPEND, so put it back in USBRESET (HcControl 0), the state a title finds
    // after a cold boot: a title's USB library that finds the controller suspended resumes it with a 20 ms sleep inside XInitDevices, and a title whose other
    // thread asks for its input devices meanwhile initializes them twice (spec/oxos_internal/25 §5).
    static const uint32_t OHCI[] = {0xFED00000, 0xFED08000};
    for (uint32_t base : OHCI) {
        auto hc = (volatile uint32_t *)base;
        hc[2] = 1; // HcCommandStatus: HostControllerReset (done within 10 us)
        for (int i = 0; i < 10000 && (hc[2] & 1); i++) {
            // Wait for the reset to finish (within 10 us; bounded).
        }
        hc[1] = 0; // HcControl: USBRESET, every list off
    }
    // AC'97: both output channels stopped. The codec's cold reset is left alone, as the stock kernel leaves it: asserting it on a codec that had been running
    // froze the codec until the power was removed, about one quick reboot in 13 (spec/oxos_internal/46 §2).
    *(volatile uint8_t *)0xFEC0011B = 0;  // PCM out: stopped
    *(volatile uint8_t *)0xFEC0017B = 0;  // S/PDIF out: stopped
    *(volatile uint32_t *)0xFD000140 = 0; // NV2A interrupts off
    // NIC (spec/oxos_internal/25 §7): transmitter and receiver off, then the descriptor engine reset and the card left as the 2BL leaves it at a cold boot
    // (shared/network/network_card.h ResetCard). A receiver left on writes every frame the network sends into the receive buffers of the title that just ended,
    // memory the next title is given. The engine's place in each ring survives a title driver's own reset (TxRxControl 0x10 alone): the next title starts
    // its ring at entry 0 while the card fills entry N, and its network never sees a frame (2026-11-28, spec 25 §7.1).
    auto nic = [](uint32_t offset) -> volatile uint32_t & {
        return *(volatile uint32_t *)(0xFEF00000 + offset);
    };
    nic(0x084) = 0; // NvTxControl
    nic(0x094) = 0; // NvRxControl
    for (int i = 0; i < 100000 && (nic(0x098) & 1); i++) {
        // Wait for a frame being received to finish (NvRxStatus busy; bounded).
    }
    nic(0x144) = 0x14; // NvTxRxControl: reset, with bit 2 (the ring positions go back to entry 0 only with it)
    (void)nic(0x144);
    Stall(10);
    nic(0x144) = 0x04;
    nic(0x104) = 0;     // NvRxRing
    nic(0x100) = 0;     // NvTxRing
    nic(0x188) = 0;     // NvAdapterControl
    nic(0x004) = 0;     // NvIrqMask
    nic(0x000) = 0x1FF; // NvIrqStatus: every pending cause acknowledged
}

} // namespace oxos::kernel_handover
