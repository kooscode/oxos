// The Boot Manager's LIVE UPDATE tab (spec/oxos_internal/54 §13): OXOS's releases on GitHub, and installing one. The work runs on its own thread; the
// screen reads GetStatus each frame.
// - The list: the network started with the console's settings, GitHub's releases API read over HTTPS, checked against the Mozilla certificate authorities
//   XODK ships (built into the XBE, so the Boot Manager stays one file).
// - Installing (user, 2026-12-05): the release zip downloaded to C:\oxos_update.zip and checked (GitHub's SHA-256 and the zip's CRC-32s), C:\OXOS backed up
//   to C:\oxos_backup.zip (the last backup replaced), the zip's OXOS folder unpacked over C:\OXOS (every OXOS setting back to the release's), the release's
//   kernel for this console made the default ([kernel_from_disk]), the zip deleted.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace boot_manager::live_update {

// The oldest release that boots from disk: the first with a version record (spec/oxos_internal/54 §6). Older ones need a reflash.
inline constexpr char FIRST_DISK_RELEASE[] = "0.6.7";

// A release on GitHub with its zip.
struct Release {
    std::string tag;      // "v0.6.7"
    std::string version;  // "0.6.7"
    std::string date;     // when it was published, "2026-12-05"
    std::string zipUrl;   // oxos_v0.6.7.zip's download address
    uint64_t zipBytes = 0;
    std::string sha256;   // GitHub's digest of the zip, "sha256:..." (empty when GitHub gives none)
    bool prerelease = false;
};

enum class ListStage : uint8_t {
    IDLE,    // not asked yet
    LISTING, // starting the network, asking GitHub
    LISTED,  // the releases are there
    FAILED,  // the list could not be read: listError says why
};

enum class InstallStage : uint8_t {
    NONE,
    DOWNLOADING,
    CHECKING,
    BACKING_UP,
    UNPACKING,
    DONE,      // installed: installedImage is the default kernel now
    FAILED,    // installError says why; installStep says how far it got
    CANCELLED, // B during the download: nothing changed
};

struct Status {
    ListStage list = ListStage::IDLE;
    std::vector<Release> releases; // newest first
    std::string listError;
    InstallStage install = InstallStage::NONE;
    std::string installVersion;    // the release being installed
    float progress = -1;           // the step's share done, 0..1; -1 when unknown
    std::string installError;
    std::string installedImage;    // C:\OXOS\bios\bios_v0.6.7_256k.bin
    bool backedUp = false;         // C:\oxos_backup.zip was written: C:\OXOS may have changed after it
};

// Asks GitHub for the releases (again, after a failure or a list). Nothing happens while a list or an install is under way.
void StartListing();

// Installs release (its bios_vX.Y.Z_256k.bin, on every console). keepSettings: the console's settings go into the release's ini files; without it they are
// the release's again, apart from the repository. Nothing happens while a list or an install is under way.
void StartInstall(const Release &release, bool keepSettings);

// Stops the download (nothing has been changed by then); later steps run to their end.
void CancelInstall();

// Back to no install, once its outcome has been shown.
void ClearInstall();

[[nodiscard]] Status GetStatus();

} // namespace boot_manager::live_update
