// The NV2A's registers that screen_capture.h decodes, and the wait for the GPU before a picture is read: on the console only (the registers at 0xFD000000,
// mapped by the kernel). Only reads: a title's GPU and display are never changed, except the CRTC index port, which is put back.
#include <screen_capture/screen_capture.h>

namespace oxos::screen_capture {

namespace {

volatile uint32_t *const NV2A = (volatile uint32_t *)0xFD000000;
volatile uint8_t *const CRTC_PORTS = (volatile uint8_t *)0xFD6013D4; // PRMCIO's VGA CRTC index (+0) and data (+1) ports

uint8_t ReadCrtcRegister(uint8_t Index) {
    uint8_t saved = CRTC_PORTS[0];
    CRTC_PORTS[0] = Index;
    uint8_t value = CRTC_PORTS[1];
    CRTC_PORTS[0] = saved;
    return value;
}

uint32_t ElapsedMs(const GPU_WAIT_CLOCK &Clock, uint32_t Start) {
    return ((Clock.Now() - Start) & Clock.Mask) / Clock.TicksPerMs;
}

} // namespace

void ReadDisplayRegisters(DISPLAY_REGISTERS &Registers) {
    Registers.Start = NV2A[0x600800 / 4];
    Registers.HDisplayEnd = NV2A[0x680820 / 4];
    Registers.VDisplayEnd = NV2A[0x680800 / 4];
    Registers.GeneralControl = NV2A[0x680600 / 4];
    uint8_t gpio;
    __asm__ volatile("inb %1, %0" : "=a"(gpio) : "Nd"((uint16_t)0x80D6));
    Registers.WidescreenGpio = gpio;
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags)::"memory"); // the index port: nothing else between the index and the data
    Registers.Cr13 = ReadCrtcRegister(0x13);
    Registers.Cr19 = ReadCrtcRegister(0x19);
    Registers.Cr25 = ReadCrtcRegister(0x25);
    Registers.Cr28 = ReadCrtcRegister(0x28);
    Registers.Cr01 = ReadCrtcRegister(0x01);
    Registers.Cr2D = ReadCrtcRegister(0x2D);
    Registers.Cr12 = ReadCrtcRegister(0x12);
    Registers.Cr07 = ReadCrtcRegister(0x07);
    __asm__ volatile("pushl %0; popfl" ::"r"(flags) : "memory", "cc");
}

uint32_t ReadGpuRegister(uint32_t Offset) {
    return NV2A[Offset / 4];
}

// The command FIFO's DMA_PUT and DMA_GET (PFIFO CACHE1, 0x3240 / 0x3244, as XODK's GPU code reads them) and PGRAPH's status (0x400700, spec/oxos_internal/24).
void ReadGpuState(GPU_STATE &State) {
    State.Put = NV2A[0x3240 / 4];
    State.Get = NV2A[0x3244 / 4];
    State.Status = NV2A[0x400700 / 4];
    State.Idle = State.Get == State.Put && State.Status == 0;
}

bool WaitForGpu(GPU_STATE &State, const GPU_WAIT_CLOCK &Clock, uint32_t LimitMs, uint32_t StuckMs, uint32_t SettleMs) {
    uint32_t start = Clock.Now(), moved = start;
    State.Get = NV2A[0x3244 / 4];
    for (;;) {
        uint32_t last = State.Get;
        State.Put = NV2A[0x3240 / 4];
        State.Get = NV2A[0x3244 / 4];
        State.Status = NV2A[0x400700 / 4];
        State.Idle = State.Get == State.Put && State.Status == 0;
        if (State.Get != last)
            moved = Clock.Now();
        if (State.Idle || ElapsedMs(Clock, start) >= LimitMs || ElapsedMs(Clock, moved) >= StuckMs)
            break;
        __asm__ volatile("pause");
    }
    for (uint32_t settle = Clock.Now(); State.Idle && ElapsedMs(Clock, settle) < SettleMs;)
        __asm__ volatile("pause");
    return State.Idle;
}

} // namespace oxos::screen_capture
