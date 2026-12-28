// The Boot Manager's LIVE UPDATE tab (live_update.hpp).
#include "live_update.hpp"

#include "boot_data.hpp"
#include "settings_merge.hpp"

#include <xodk/network/network.hpp>
#include <xodk/network/tls.hpp>
#include <xodk/runtime/files/ini.hpp>
#include <xodk/runtime/files/json.hpp>
#include <xodk/runtime/files/zip.hpp>

#include <xodk/crypto/hash.hpp>
#include <xodk/title/title.hpp>

#include <malloc.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace boot_manager::live_update {

namespace {

namespace tls = xodk::network::tls;
namespace ini = xodk::runtime::files::ini;
namespace json = xodk::runtime::files::json;
namespace zip = xodk::runtime::files::zip;

// The XBE's section with the Mozilla certificate authorities XODK ships (its share/certificates, MPL-2.0; the Makefile's XODK_XBE_FILES). It is not loaded
// with the title: 200 KB, read from the XBE's file when the network is used.
constexpr char CA_SECTION[] = "ca_bundle";
constexpr size_t MOST_CA_BYTES = 1u << 20;

constexpr char RELEASES_API[] = "https://api.github.com/repos/"; // + OWNER/NAME (the live_update_repo setting) + RELEASES_LIST
constexpr char RELEASES_LIST[] = "/releases?per_page=30";
constexpr size_t MOST_LIST_BYTES = 4u << 20; // the releases' list with their notes
constexpr char UPDATE_ZIP[] = "C:\\oxos_update.zip";
constexpr char BACKUP_ZIP[] = "C:\\oxos_backup.zip";
constexpr char OXOS_FOLDER[] = "C:\\OXOS";
constexpr char RELEASE_INI[] = "C:\\oxos_update.ini"; // a release's ini file while the console's settings go into it
constexpr char ZIP_OXOS_FOLDER[] = "OXOS/"; // the release zip's C:\OXOS (its other top-level files are for the PC)
// Not backed up: the crash dumps (67 MB each, for debugging, not settings; spec/oxos_internal/53), the kernel's cache (made again at every cold boot) and
// the trainers (a thousand files the install leaves alone; user, 2026-12-05).
constexpr const char *NOT_BACKED_UP[] = {"crash", "cache", "trainers"};
// Not installed from the release: its trainers (the console's own stay as they are; user, 2026-12-05).
constexpr char ZIP_TRAINERS_FOLDER[] = "OXOS/trainers/";

std::mutex lock;              // guards status and busy
Status status;
bool busy = false;            // a list or an install is under way
std::atomic<bool> cancelled;  // B during the download
// The certificate authorities, while a list or an install needs them (used by its thread alone).
tls::CertificateAuthorities authorities;
tls::ClientSettings clientSettings; // its authorities: null when they are not loaded
bool filesReplaced = false;         // an install has begun to replace C:\OXOS, this XBE's file included: the authorities stay loaded from then on

// The client settings with the certificate authorities, read from this XBE's file when they are not loaded; nullptr when they cannot be.
const tls::ClientSettings *GetClientSettings()
{
    if (clientSettings.authorities)
        return &clientSettings;
    std::vector<uint8_t> bundle;
    if (xodk::title::ReadOwnSection(CA_SECTION, MOST_CA_BYTES, &bundle) != xodk::title::SectionResult::SUCCESS)
        return nullptr;
    if (tls::AddCertificateAuthorities(authorities, std::as_bytes(std::span(bundle))) != tls::Result::SUCCESS)
        return nullptr;
    clientSettings.authorities = &authorities;
    return &clientSettings;
}

// Frees the authorities at the end of a list or an install, before the next one can start. Once the files are replaced they stay: the XBE's file is then
// the release's, which may not have the section.
void FreeClientSettings()
{
    if (filesReplaced)
        return;
    clientSettings.authorities = nullptr;
    authorities = {};
    malloc_trim(0); // the heap keeps freed memory: 640 KB after the certificates
}

void FinishList(ListStage stage, std::vector<Release> releases, const std::string &error)
{
    FreeClientSettings();
    std::lock_guard<std::mutex> guard(lock);
    status.list = stage;
    if (stage == ListStage::LISTED)
        status.releases = std::move(releases);
    status.listError = error;
    busy = false;
}

// The network with the console's settings; an error to show, empty when it runs.
std::string StartNetwork()
{
    xodk::network::InitializeResult started = xodk::network::Initialize(nullptr);
    if (started != xodk::network::InitializeResult::SUCCESS)
        return std::string("No network: ") + xodk::network::DescribeInitializeResult(started);
    return {};
}

// The releases in GitHub's answer that carry their zip, "oxos_vX.Y.Z.zip"; drafts left out.
bool ReadReleases(const std::string &body, std::vector<Release> *releases)
{
    json::Document document;
    if (json::Document::ParseText(body, {}, &document, nullptr) != json::Result::SUCCESS)
        return false;
    json::Value list = document.GetRoot();
    for (size_t index = 0; index < list.CountItems(); index++) {
        json::Value item = list.GetElement(index);
        if (item.GetMember("draft").GetBoolValue(false))
            continue;
        Release release;
        release.tag = item.GetMember("tag_name").GetStringValue("");
        release.version = !release.tag.empty() && release.tag[0] == 'v' ? release.tag.substr(1) : release.tag;
        release.date = item.GetMember("published_at").GetStringValue("").substr(0, 10);
        release.prerelease = item.GetMember("prerelease").GetBoolValue(false);
        std::string zipName = "oxos_" + release.tag + ".zip";
        json::Value assets = item.GetMember("assets");
        for (size_t asset = 0; asset < assets.CountItems(); asset++) {
            json::Value file = assets.GetElement(asset);
            if (file.GetMember("name").GetStringValue("") != zipName)
                continue;
            release.zipUrl = file.GetMember("browser_download_url").GetStringValue("");
            release.zipBytes = file.GetMember("size").GetUnsignedValue(0);
            release.sha256 = file.GetMember("digest").GetStringValue("");
        }
        if (!release.tag.empty() && !release.zipUrl.empty())
            releases->push_back(release);
    }
    return true;
}

void ListReleases()
{
    std::string error = StartNetwork();
    if (!error.empty()) {
        FinishList(ListStage::FAILED, {}, error);
        return;
    }
    const tls::ClientSettings *settings = GetClientSettings();
    if (!settings) {
        FinishList(ListStage::FAILED, {}, "The certificate authorities could not be loaded");
        return;
    }
    std::string address = boot_data::ReadLiveUpdateRepo();
    std::string repo = boot_data::ParseLiveUpdateRepo(address);
    if (repo.empty()) {
        FinishList(ListStage::FAILED, {}, "live_update_repo is not a GitHub address: " + address);
        return;
    }
    std::string url = RELEASES_API + repo + RELEASES_LIST;
    tls::HttpResponse response;
    tls::Result got = tls::HttpsGet(url.c_str(), *settings, &response, MOST_LIST_BYTES);
    if (got != tls::Result::SUCCESS) {
        FinishList(ListStage::FAILED, {}, std::string("GitHub did not answer: ") + tls::DescribeResult(got));
        return;
    }
    if (response.status != 200) {
        FinishList(ListStage::FAILED, {}, "GitHub answered " + std::to_string(response.status));
        return;
    }
    std::vector<Release> releases;
    if (!ReadReleases(response.body, &releases)) {
        FinishList(ListStage::FAILED, {}, "GitHub's answer could not be read");
        return;
    }
    FinishList(ListStage::LISTED, std::move(releases), {});
}

// --- Installing

void SetStep(InstallStage stage, float progress)
{
    std::lock_guard<std::mutex> guard(lock);
    status.install = stage;
    status.progress = progress;
}

void FinishInstall(InstallStage stage, const std::string &error, const std::string &image = {})
{
    FreeClientSettings();
    std::lock_guard<std::mutex> guard(lock);
    status.install = stage;
    status.installError = error;
    status.installedImage = image;
    busy = false;
}

// The release zip at UPDATE_ZIP, checked against GitHub's SHA-256 as it arrives; an error to show, empty when it is there.
std::string Download(const Release &release)
{
    namespace hash = xodk::crypto::hash;
    const tls::ClientSettings *settings = GetClientSettings();
    if (!settings)
        return "The certificate authorities could not be loaded";
    hash::SHA256Digest expected{};
    bool hasDigest = hash::ParseDigestHex(release.sha256, &expected);
    tls::DownloadSettings download;
    download.expectedSHA256 = hasDigest ? &expected : nullptr;
    download.reportProgress = [](uint64_t received, uint64_t total) {
        SetStep(InstallStage::DOWNLOADING, total > 0 ? static_cast<float>(static_cast<double>(received) / static_cast<double>(total)) : -1.0f);
        return !cancelled.load();
    };
    int httpStatus = 0;
    tls::Result got = tls::DownloadFileOverHttps(release.zipUrl.c_str(), *settings, download, UPDATE_ZIP, &httpStatus);
    if (got == tls::Result::SUCCESS)
        return {};
    if (got == tls::Result::STOPPED)
        return "cancelled";
    if (got == tls::Result::CHECKSUM_MISMATCH)
        return "The download is damaged (its SHA-256 is wrong)";
    if (got == tls::Result::HTTP_ERROR_STATUS)
        return "GitHub answered " + std::to_string(httpStatus);
    return std::string("The download failed: ") + tls::DescribeResult(got);
}

// Makes every folder of path that is not there ("C:\OXOS\apps\x.xbe": C:\OXOS and C:\OXOS\apps; path ending in '\': that folder too).
void MakeFolders(const std::string &path)
{
    for (size_t at = path.find('\\', 3); at != std::string::npos; at = path.find('\\', at + 1)) {
        std::string folder = path.substr(0, at);
        struct stat info{};
        if (stat(folder.c_str(), &info) != 0)
            static_cast<void>(mkdir(folder.c_str(), 0777));
    }
}

// The release's ini file over the console's at target, with the console's settings in it. The console's file stays whole until the merged one replaces it.
// An error to show, empty when done.
std::string UnpackSettings(zip::Reader &reader, const zip::Entry &entry, const std::string &target)
{
    ini::Document console;
    ini::Result read = ini::Document::LoadFile(target.c_str(), &console);
    if (read != ini::Result::SUCCESS)
        return target + ": " + ini::DescribeResult(read);
    zip::Result written = reader.ExtractEntry(entry.path, RELEASE_INI);
    if (written != zip::Result::SUCCESS)
        return target + ": " + zip::DescribeResult(written);
    ini::Document release;
    ini::Result merged = ini::Document::LoadFile(RELEASE_INI, &release);
    std::remove(RELEASE_INI);
    if (merged == ini::Result::SUCCESS)
        merged = settings_merge::MergeSettings(target, console, &release);
    if (merged == ini::Result::SUCCESS)
        merged = release.SaveFile(target.c_str());
    return merged == ini::Result::SUCCESS ? std::string() : target + ": " + ini::DescribeResult(merged);
}

// The zip's OXOS folder over C:\OXOS, file by file (each checked against its CRC-32 before it replaces the old one), the console's settings kept with
// keepSettings; an error to show, empty when done.
std::string Unpack(zip::Reader &reader, bool keepSettings)
{
    const std::vector<zip::Entry> &entries = reader.ListEntries();
    size_t done = 0;
    for (const zip::Entry &entry : entries) {
        done++;
        if (entry.path.rfind(ZIP_OXOS_FOLDER, 0) != 0 || entry.path.size() == sizeof(ZIP_OXOS_FOLDER) - 1)
            continue;
        if (entry.path.rfind(ZIP_TRAINERS_FOLDER, 0) == 0)
            continue;
        std::string target = std::string(OXOS_FOLDER) + "\\" + entry.path.substr(sizeof(ZIP_OXOS_FOLDER) - 1);
        for (char &c : target) {
            if (c == '/')
                c = '\\';
        }
        MakeFolders(entry.isFolder ? target + "\\" : target);
        settings_merge::Action action = settings_merge::Action::REPLACE;
        struct stat info{};
        if (keepSettings && !entry.isFolder && stat(target.c_str(), &info) == 0)
            action = settings_merge::ChooseAction(target);
        if (action == settings_merge::Action::MERGE) {
            std::string error = UnpackSettings(reader, entry, target);
            if (!error.empty())
                return error;
        } else if (!entry.isFolder && action == settings_merge::Action::REPLACE) {
            zip::Result written = reader.ExtractEntry(entry.path, target.c_str());
            if (written != zip::Result::SUCCESS)
                return target + ": " + zip::DescribeResult(written);
        }
        SetStep(InstallStage::UNPACKING, static_cast<float>(done) / static_cast<float>(entries.size()));
    }
    return {};
}

// What is in C:\OXOS that the backup takes: everything but NOT_BACKED_UP.
std::vector<std::filesystem::directory_entry> ListBackedUp(std::error_code &error)
{
    std::vector<std::filesystem::directory_entry> items;
    for (const std::filesystem::directory_entry &item : std::filesystem::directory_iterator(OXOS_FOLDER, error)) {
        std::string name = item.path().filename().string();
        bool skipped = false;
        for (const char *folder : NOT_BACKED_UP)
            skipped = skipped || strcasecmp(name.c_str(), folder) == 0;
        if (!skipped)
            items.push_back(item);
    }
    return items;
}

// The bytes of a file, or of everything in a folder.
uint64_t CountBytes(const std::filesystem::directory_entry &item)
{
    std::error_code error;
    if (!item.is_directory(error))
        return item.file_size(error);
    uint64_t bytes = 0;
    for (const std::filesystem::directory_entry &inside : std::filesystem::recursive_directory_iterator(item.path(), error)) {
        if (!inside.is_directory(error))
            bytes += inside.file_size(error);
    }
    return bytes;
}

// C:\OXOS into backup under OXOS/, quickly compressed (most of its bytes are packed images and video already), with the share done as progress.
zip::Result BackUp(zip::Writer &backup)
{
    std::error_code error;
    std::vector<std::filesystem::directory_entry> items = ListBackedUp(error);
    if (error)
        return zip::Result::READ_FAILED;
    uint64_t total = 0;
    for (const std::filesystem::directory_entry &item : items)
        total += CountBytes(item);
    backup.SetCompression(zip::Compression::FAST);
    uint64_t before = 0; // the bytes of the items already added
    auto report = [&](uint64_t done) {
        SetStep(InstallStage::BACKING_UP, total > 0 ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : -1.0f);
    };
    for (const std::filesystem::directory_entry &item : items) {
        std::string name = item.path().filename().string();
        std::string source = std::string(OXOS_FOLDER) + "\\" + name;
        zip::Result added;
        if (item.is_directory(error)) {
            added = backup.AddFolder(source.c_str(), "OXOS/" + name, [&](const zip::Progress &progress) {
                report(before + progress.bytesDone);
                return true;
            });
        } else {
            added = backup.AddFile(source.c_str(), "OXOS/" + name);
        }
        if (added != zip::Result::SUCCESS)
            return added;
        before += CountBytes(item);
        report(before);
    }
    return zip::Result::SUCCESS;
}

void Install(Release release, bool keepSettings)
{
    std::string error = StartNetwork();
    if (error.empty())
        error = Download(release);
    if (error == "cancelled") {
        std::remove(UPDATE_ZIP);
        FinishInstall(InstallStage::CANCELLED, {});
        return;
    }
    if (!error.empty()) {
        std::remove(UPDATE_ZIP);
        FinishInstall(InstallStage::FAILED, error);
        return;
    }
    // The zip: whole, and holding this console's kernel.
    SetStep(InstallStage::CHECKING, -1);
    zip::Reader reader;
    zip::ExtractReport report;
    zip::Result opened = zip::Reader::OpenFile(UPDATE_ZIP, &reader);
    if (opened == zip::Result::SUCCESS)
        opened = reader.CheckEntries(&report, OXOS_FOLDER, [](const zip::Progress &progress) {
            uint64_t total = std::max<uint64_t>(1, progress.bytesTotal);
            SetStep(InstallStage::CHECKING, static_cast<float>(static_cast<double>(progress.bytesDone) / static_cast<double>(total)));
            return true;
        });
    // One image for every console (1.0 to 1.6): Kernel From Disk takes only its kernel (spec/oxos_internal/54 §13).
    std::string imageName = "bios_v" + release.version + "_256k.bin";
    bool hasImage = false;
    if (opened == zip::Result::SUCCESS) {
        for (const zip::Entry &entry : reader.ListEntries())
            hasImage = hasImage || entry.path == std::string(ZIP_OXOS_FOLDER) + "bios/" + imageName;
    }
    if (opened != zip::Result::SUCCESS || !hasImage) {
        reader = zip::Reader();
        std::remove(UPDATE_ZIP);
        // A damaged zip, or one holding a file this disk cannot take (named by the report).
        std::string why = "The release has no " + imageName;
        if (opened == zip::Result::INVALID_ARCHIVE || opened == zip::Result::CHECKSUM_MISMATCH)
            why = std::string("The download is damaged: ") + zip::DescribeResult(opened);
        else if (opened != zip::Result::SUCCESS)
            why = zip::DescribeResult(opened) + (report.problemPaths.empty() ? std::string() : ": " + report.problemPaths.front());
        FinishInstall(InstallStage::FAILED, why);
        return;
    }
    // The backup: C:\OXOS as it is, the last backup replaced.
    SetStep(InstallStage::BACKING_UP, -1);
    zip::Writer backup;
    zip::Result saved = zip::Writer::CreateFile(BACKUP_ZIP, &backup);
    if (saved == zip::Result::SUCCESS)
        saved = BackUp(backup);
    if (saved == zip::Result::SUCCESS)
        saved = backup.Finish();
    if (saved != zip::Result::SUCCESS) {
        reader = zip::Reader();
        std::remove(UPDATE_ZIP);
        FinishInstall(InstallStage::FAILED, std::string("Couldn't back up C:\\OXOS: ") + zip::DescribeResult(saved));
        return;
    }
    // The release over C:\OXOS, then its kernel as the default.
    {
        std::lock_guard<std::mutex> guard(lock);
        status.backedUp = true;
    }
    SetStep(InstallStage::UNPACKING, 0);
    filesReplaced = true;
    // The console's repository stays (the release's oxos_settings.ini names OXOS's own).
    std::string repo = boot_data::ReadLiveUpdateRepo();
    error = Unpack(reader, keepSettings);
    reader = zip::Reader();
    std::remove(UPDATE_ZIP);
    if (!error.empty()) {
        FinishInstall(InstallStage::FAILED, "Unpacking stopped at " + error);
        return;
    }
    std::string image = std::string(OXOS_FOLDER) + "\\bios\\" + imageName;
    if (!boot_data::WriteDefaultKernel(image) || !boot_data::WriteLiveUpdateRepo(repo)) {
        FinishInstall(InstallStage::FAILED, "Couldn't write oxos_settings.ini");
        return;
    }
    FinishInstall(InstallStage::DONE, {}, image);
}

} // namespace

void StartListing()
{
    {
        std::lock_guard<std::mutex> guard(lock);
        if (busy)
            return;
        busy = true;
        status.list = ListStage::LISTING;
        status.listError.clear();
    }
    std::thread(ListReleases).detach();
}

void StartInstall(const Release &release, bool keepSettings)
{
    {
        std::lock_guard<std::mutex> guard(lock);
        if (busy)
            return;
        busy = true;
        status.install = InstallStage::DOWNLOADING;
        status.installVersion = release.version;
        status.progress = 0;
        status.installError.clear();
        status.installedImage.clear();
        status.backedUp = false;
    }
    cancelled = false;
    std::thread(Install, release, keepSettings).detach();
}

void CancelInstall()
{
    cancelled = true;
}

void ClearInstall()
{
    std::lock_guard<std::mutex> guard(lock);
    if (!busy)
        status.install = InstallStage::NONE;
}

Status GetStatus()
{
    std::lock_guard<std::mutex> guard(lock);
    return status;
}

} // namespace boot_manager::live_update
