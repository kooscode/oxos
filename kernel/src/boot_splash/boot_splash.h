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
// The version line under the File Manager hint, once the kernel that runs the console is known (spec/oxos_internal/54 §7).
void ShowSplashVersion();
void StopSplash();    // the splash ends; the boot-only pages stay
// Kernel From Disk (spec/oxos_internal/54 §4): the flashed kernel's splash frame, left on screen for the disk kernel (HandOverSplash), which takes it at its
// entry (TakeHandedScreen, before the memory manager) and starts its own splash from it.
ULONG HandOverSplash(ULONG *Bytes);
void TakeHandedScreen(ULONG Physical, ULONG Bytes);
// The splash ends and the boot-only pages are freed (a title starts). KeepPicture: its last picture stays on screen until the title's mode set (the boot
// video player, spec/oxos_internal/38 §2), so the display keeps its picture and its signal.
void EndSplash(bool KeepPicture = false);

} // namespace xk::boot_splash
