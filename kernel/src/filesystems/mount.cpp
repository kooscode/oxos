// Which file system mounts a volume: the I/O manager asks these routines when a device is first opened.
#include <filesystems/filesystems.h>
#include <storage/storage.h>
#include <filesystems/hddfs/hddfs.h>
#include <kernel_modules/kernel_modules.h>

namespace xk::filesystems {

// A UDF volume was mounted since the last quick reboot: the kernel modules, its file system among them, stay mapped until the next one.
static bool UDFKept;

// UDF is a kernel module (kernel/modules/udf.cpp, spec/oxos_internal/43 §3): mapped for the first disc that may be a DVD-video, and kept once one is mounted.
// Without a cache file the disc is not recognised; without the memory the open fails, and the next one tries again. The thread cannot be suspended while it
// maps them (a critical region): every later use of the modules would wait for it.
static NTSTATUS MountUDFVolume(PDEVICE_OBJECT TargetDevice) {
    NTSTATUS status = STATUS_UNRECOGNIZED_VOLUME;
    KeEnterCriticalRegion();
    if (UDFKept || kernel_modules::LoadKernelModules()) {
        status = kernel_modules::Modules->MountUDFVolume(TargetDevice);
        if (NT_SUCCESS(status))
            UDFKept = true;
        else if (!UDFKept)
            kernel_modules::UnloadKernelModules();
    } else if (kernel_modules::LoadLackedMemory) {
        status = STATUS_INSUFFICIENT_RESOURCES;
    }
    KeLeaveCriticalRegion();
    return status;
}

// CD-ROM: XDVDFS first, then UDF (DVD-video) when XDVDFS does not recognise the media (spec/stock/04c §2, spec/stock/04d).
static NTSTATUS MountDvdVolume(PDEVICE_OBJECT TargetDevice) {
    NTSTATUS status = XdvdfsMountVolume(TargetDevice);
    return status == STATUS_UNRECOGNIZED_VOLUME ? MountUDFVolume(TargetDevice) : status;
}

// Disks: the folder partitions of an exFAT disk mount as exFAT views; every other partition as FATX.
static NTSTATUS MountDiskVolume(PDEVICE_OBJECT TargetDevice) {
    PCSZ folder = hardware::ide::FolderOfPartition(TargetDevice);
    return folder ? EXFATMountVolume(TargetDevice, folder) : FATXMountVolume(TargetDevice);
}

void InitFileSystems() {
    io::RegisteredFileSystems.Disk = MountDiskVolume;
    io::RegisteredFileSystems.CdRom = MountDvdVolume;
    io::RegisteredFileSystems.Raw = RawMountVolume;
}

} // namespace xk::filesystems
