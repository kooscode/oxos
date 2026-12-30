// The audio processor (APU) stopped at a quick reboot (spec/oxos_internal/46 §3a): handed over running by a title that left with its sound on, it could leave
// every later title without sound until the console was switched off. Register writes only, no front-end methods: one sent to a front end waiting at a trap
// never completes. Interrupts must be off. For the kernel only: oxos_loader.xbe needs just bus_masters.h, as XODK's start-up stops an APU it finds running.
// Header-only and always inlined.
#pragma once

#include <c_library.h>

namespace oxos::kernel_handover {

constexpr uint32_t APU_BASE = 0xFE800000;

// The APU's registers, by their offset from its base.
constexpr uint32_t APU_INTERRUPT_ENABLE = 0x1004;     // bit 0: every interrupt
constexpr uint32_t APU_FRONT_END_CONTROL = 0x1100;    // bits 5-7: what it does with methods
constexpr uint32_t APU_FRONT_END_WRITABLE = 0x1510;   // bit 0: its registers can be written, else a write is a trap
constexpr uint32_t APU_SETUP_ENGINE_CONTROL = 0x2000; // bits 3-4: the mode, 0 off
constexpr uint32_t APU_FIRST_VOICE_LIST = 0x2054;     // nine registers: the top, current and next voice of the 2D, 3D and multipass lists
constexpr uint32_t APU_LAST_VOICE_LIST = 0x2074;
constexpr uint32_t APU_GLOBAL_DSP_RESET = 0x3FFFC;    // bit 0: out of reset, bit 1: running
constexpr uint32_t APU_ENCODE_DSP_RESET = 0x5FFFC;    // the same bits

constexpr uint32_t APU_FRONT_END_MODE = 0xE0;
constexpr uint32_t APU_FRONT_END_HALTED = 0x80;
constexpr uint32_t APU_SETUP_ENGINE_MODE = 0x18;
constexpr uint32_t APU_NO_VOICE = 0xFFFF;
constexpr uint32_t APU_FRAME_END_MICROSECONDS = 2000; // the frame it is in ends: 667 us, with room for a faster CPU, on which a stall is shorter

// Stops the APU; writes nothing when its setup engine is off (no sound was started, or the title stopped it). Base is APU_BASE (the unit tests' own memory
// otherwise), Stall waits a number of microseconds (KeStallExecutionProcessor).
template <typename STALL> [[gnu::always_inline]] inline void StopAudioProcessor(uintptr_t Base, STALL Stall) {
    auto apu = [Base](uint32_t offset) -> volatile uint32_t & {
        return *(volatile uint32_t *)(Base + offset);
    };
    if (!(apu(APU_SETUP_ENGINE_CONTROL) & APU_SETUP_ENGINE_MODE))
        return;
    apu(APU_INTERRUPT_ENABLE) = apu(APU_INTERRUPT_ENABLE) & ~1u;
    apu(APU_FRONT_END_WRITABLE) = apu(APU_FRONT_END_WRITABLE) | 1;
    apu(APU_FRONT_END_CONTROL) = (apu(APU_FRONT_END_CONTROL) & ~APU_FRONT_END_MODE) | APU_FRONT_END_HALTED;
    apu(APU_SETUP_ENGINE_CONTROL) = apu(APU_SETUP_ENGINE_CONTROL) & ~APU_SETUP_ENGINE_MODE;
    Stall(APU_FRAME_END_MICROSECONDS);
    for (uint32_t list = APU_FIRST_VOICE_LIST; list <= APU_LAST_VOICE_LIST; list += 4)
        apu(list) = APU_NO_VOICE;
    // The DSPs last: the global DSP put into reset while the front end still ran, with delay-line effects playing, froze consoles at the next sound start.
    apu(APU_GLOBAL_DSP_RESET) = 0;
    apu(APU_ENCODE_DSP_RESET) = 1;
}

} // namespace oxos::kernel_handover
