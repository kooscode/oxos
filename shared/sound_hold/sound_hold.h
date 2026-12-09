// The title's sound held while the console stands still (spec/oxos_internal/49 §1.3): oxos_igs's screenshot, around its oxos_title_pause
// (spec/oxos_internal/48 §3.5), and every debugger stop (spec/oxos_internal/51 §6). Suspended threads and a stopped CPU do not stop the sound hardware:
// the APU goes on mixing and the AC'97 controller goes on playing its buffers, so the console loops its last fraction of a second (a loud buzz) until the
// title runs again. Held: the APU's sample counter stopped first (it mixes no more frames, so its buffers stay as they are), then both AC'97 outputs stopped
// (silence); released in reverse. Only the bits the hold cleared are set again, the rest as the hardware has them then. Console only (hardware registers,
// mapped: a caller that can run before the kernel maps them checks first); no kernel calls.
#pragma once
#include <c_library.h> // uint8_t, uint32_t: from the SDK in an extension, else the standard headers

namespace oxos::sound_hold {

constexpr uint32_t APU_SETUP_CONTROL = 0xFE802000; // the APU's setup engine control: bits 3-4 its sample counter's mode, 0 stopped
constexpr uint32_t APU_COUNTER_MODE = 0x18;
constexpr uint32_t AC97_PCM_OUT_CONTROL = 0xFEC0011B;   // the AC'97 PCM output's control byte: bit 0 runs its bus master
constexpr uint32_t AC97_SPDIF_OUT_CONTROL = 0xFEC0017B; // the S/PDIF output's
constexpr uint8_t AC97_RUN = 0x01;

// What a hold stopped, for its release.
struct SOUND_HOLD {
    bool Held;              // the hold stopped something: an output was playing
    uint32_t CounterMode;   // the APU sample counter's mode bits the hold cleared (0: it was stopped already)
    uint8_t PcmRunning;     // AC97_RUN when the PCM output was playing
    uint8_t SpdifRunning;   // AC97_RUN when the S/PDIF output was playing
};

inline volatile uint32_t &AccessApuSetupControl() {
    return *(volatile uint32_t *)APU_SETUP_CONTROL;
}

inline volatile uint8_t &AccessAc97Control(uint32_t Address) {
    return *(volatile uint8_t *)Address;
}

// Stops the title's sound where it is. Nothing is touched while neither output plays (no title sound yet, or the hardware not set up: its registers then
// read all ones).
inline void HoldSound(SOUND_HOLD &Hold) {
    Hold = {};
    uint8_t pcm = AccessAc97Control(AC97_PCM_OUT_CONTROL), spdif = AccessAc97Control(AC97_SPDIF_OUT_CONTROL);
    if (pcm == 0xFF || spdif == 0xFF || !((pcm | spdif) & AC97_RUN))
        return;
    Hold.Held = true;
    Hold.PcmRunning = pcm & AC97_RUN;
    Hold.SpdifRunning = spdif & AC97_RUN;
    uint32_t control = AccessApuSetupControl();
    Hold.CounterMode = control & APU_COUNTER_MODE;
    AccessApuSetupControl() = control & ~APU_COUNTER_MODE;
    AccessAc97Control(AC97_PCM_OUT_CONTROL) = pcm & ~AC97_RUN;
    AccessAc97Control(AC97_SPDIF_OUT_CONTROL) = spdif & ~AC97_RUN;
}

// Lets the sound go on from where HoldSound stopped it.
inline void ReleaseSound(SOUND_HOLD &Hold) {
    if (!Hold.Held)
        return;
    Hold.Held = false;
    AccessAc97Control(AC97_PCM_OUT_CONTROL) = AccessAc97Control(AC97_PCM_OUT_CONTROL) | Hold.PcmRunning;
    AccessAc97Control(AC97_SPDIF_OUT_CONTROL) = AccessAc97Control(AC97_SPDIF_OUT_CONTROL) | Hold.SpdifRunning;
    AccessApuSetupControl() = AccessApuSetupControl() | Hold.CounterMode;
}

} // namespace oxos::sound_hold
