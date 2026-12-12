// The boot splash (src/boot_splash/, spec/oxos_internal/00_boot_splash.md). Boot-only code, freed before the first title starts, except EndSplash. The splash
// draws with the kernel's graphics (graphics/graphics.h).
#pragma once
#include <runtime/types.h>

namespace xk::boot_splash {

// The boot splash (splash.cpp).
void StartSplash();
void TakeSplashRecord(bool QuickReboot);
bool IsSplashPage(ULONG pfn);
// Until the splash has ended (at once without one); its controller read is final then (cold boot).
void WaitForSplash();
void StopSplash();    // the splash ends; the boot-only pages stay
// A line of text above the hint, drawn at once and kept until the splash ends (the drive's wait for a disc, spec/oxos_internal/36 §2). Cold boot only.
void ShowSplashLine(const char *Text);
// Kernel From Disk (spec/oxos_internal/54 §4): the flashed kernel's splash frame, left on screen for the disk kernel (HandOverSplash), which takes it at its
// entry (TakeHandedScreen, before the memory manager) and starts its own splash from it.
ULONG HandOverSplash(ULONG *Bytes);
void TakeHandedScreen(ULONG Physical, ULONG Bytes);
// What becomes of the splash's last picture when it ends (EndSplash).
enum class SplashPicture {
    FREED,          // the screen off and the picture freed (a fatal error screen takes the display)
    KEPT_ON_SCREEN, // on screen until the next mode set (the boot video player, spec/oxos_internal/38 §2): the display keeps its picture and its signal
    SAVED_DISPLAY,  // the saved display for the first title, on screen until it shows its own frame (spec/oxos_internal/00 §3)
};
// The splash ends and the boot-only pages are freed (a title starts, or a fatal error screen).
void EndSplash(SplashPicture Picture);

} // namespace xk::boot_splash
