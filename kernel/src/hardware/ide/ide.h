// The IDE drives (src/hardware/ide/, spec/stock/04): the channel (ide_channel.cpp), the hard disk (hard_disk.cpp, 48-bit addressing:
// spec/oxos_internal/04_lba48.md) and the DVD drive (dvd_drive.cpp). What sits on them (the disk's layout, formatting, virtual discs) is in storage/.
#pragma once
#include <io/io.h>

typedef BOOLEAN(NTAPI *PIDE_INTERRUPT_ROUTINE)();
typedef void(NTAPI *PIDE_FINISHIO_ROUTINE)();
typedef BOOLEAN(NTAPI *PIDE_POLL_RESET_COMPLETE_ROUTINE)();
typedef void(NTAPI *PIDE_TIMEOUT_EXPIRED_ROUTINE)();
typedef void(NTAPI *PIDE_START_PACKET_ROUTINE)(PDEVICE_OBJECT DeviceObject, PIRP Irp);
typedef void(NTAPI *PIDE_START_NEXT_PACKET_ROUTINE)();

// Exported as IdexChannelObject (ordinal 357). 4-byte packed: the timer sits at 0x6C.
#pragma pack(push, 4)
typedef struct _IDE_CHANNEL_OBJECT {
    PIDE_INTERRUPT_ROUTINE InterruptRoutine;
    PIDE_FINISHIO_ROUTINE FinishIoRoutine;
    PIDE_POLL_RESET_COMPLETE_ROUTINE PollResetCompleteRoutine;
    PIDE_TIMEOUT_EXPIRED_ROUTINE TimeoutExpiredRoutine;
    PIDE_START_PACKET_ROUTINE StartPacketRoutine;
    PIDE_START_NEXT_PACKET_ROUTINE StartNextPacketRoutine;
    KIRQL InterruptIrql;
    BOOLEAN ExpectingBusMasterInterrupt;
    BOOLEAN StartPacketBusy;
    BOOLEAN StartPacketRequested;
    UCHAR Timeout;
    UCHAR IoRetries;
    UCHAR MaximumIoRetries;
    PIRP CurrentIrp;
    KDEVICE_QUEUE DeviceQueue;
    ULONG PhysicalRegionDescriptorTablePhysical;
    KDPC TimerDpc;
    KDPC FinishDpc;
    KTIMER Timer;
    KINTERRUPT InterruptObject;
} IDE_CHANNEL_OBJECT, *PIDE_CHANNEL_OBJECT;
#pragma pack(pop)
XK_OFFSET(IDE_CHANNEL_OBJECT, InterruptIrql, 0x18);
XK_OFFSET(IDE_CHANNEL_OBJECT, CurrentIrp, 0x20);
XK_OFFSET(IDE_CHANNEL_OBJECT, PhysicalRegionDescriptorTablePhysical, 0x30);
XK_OFFSET(IDE_CHANNEL_OBJECT, FinishDpc, 0x50);
XK_OFFSET(IDE_CHANNEL_OBJECT, Timer, 0x6C);
XK_OFFSET(IDE_CHANNEL_OBJECT, InterruptObject, 0x94);

XBAPI IDE_CHANNEL_OBJECT IdexChannelObject;

typedef struct _PARTITION_INFORMATION {
    LARGE_INTEGER StartingOffset;
    LARGE_INTEGER PartitionLength;
    ULONG HiddenSectors;
    ULONG PartitionNumber;
    UCHAR PartitionType;
    BOOLEAN BootIndicator;
    BOOLEAN RecognizedPartition;
    BOOLEAN RewritePartition;
} PARTITION_INFORMATION, *PPARTITION_INFORMATION;

#pragma pack(push, 4)

typedef struct _IDE_DISK_EXTENSION {
    PDEVICE_OBJECT DeviceObject;
    PARTITION_INFORMATION PartitionInformation;
} IDE_DISK_EXTENSION, *PIDE_DISK_EXTENSION;
#pragma pack(pop)
XK_SIZE(PARTITION_INFORMATION, 0x20);
XK_SIZE(IDE_DISK_EXTENSION, 0x24);

typedef struct _DISK_GEOMETRY {
    LARGE_INTEGER Cylinders;
    ULONG MediaType;
    ULONG TracksPerCylinder;
    ULONG SectorsPerTrack;
    ULONG BytesPerSector;
} DISK_GEOMETRY, *PDISK_GEOMETRY;
XK_SIZE(DISK_GEOMETRY, 0x18);

constexpr ULONG IOCTL_DISK_GET_DRIVE_GEOMETRY = 0x70000, IOCTL_DISK_VERIFY = 0x70014, IOCTL_DISK_GET_PARTITION_INFO = 0x74004, IOCTL_IDE_PASS_THROUGH = 0x4D028,
                IOCTL_CDROM_CHECK_VERIFY = 0x24800;
constexpr NTSTATUS STATUS_IO_DEVICE_ERROR = (NTSTATUS)0xC0000185, STATUS_IO_TIMEOUT = (NTSTATUS)0xC00000B5, STATUS_DEVICE_NOT_READY = (NTSTATUS)0xC00000A3,
                   STATUS_BUFFER_TOO_SMALL_IO = (NTSTATUS)0xC0000023, STATUS_DISK_RESET_FAILED = (NTSTATUS)0xC000016B;

// IOCTL_IDE_PASS_THROUGH buffer (input = output). On return the register bytes hold the drive's error (Features), count, LBA bytes and status (Command).
typedef struct _IDEREGS {
    UCHAR bFeaturesReg, bSectorCountReg, bSectorNumberReg, bCylLowReg, bCylHighReg, bDriveHeadReg, bCommandReg, bHostSendsData;
} IDEREGS;
typedef struct _ATA_PASS_THROUGH {
    IDEREGS IdeReg;
    ULONG DataBufferSize;
    PVOID DataBuffer;
} ATA_PASS_THROUGH;
XK_SIZE(ATA_PASS_THROUGH, 0x10);
constexpr NTSTATUS STATUS_REQUEST_ABORTED = (NTSTATUS)0xC0000240; // the drive stayed busy: the channel was reset

// The disk's exports (spec/stock/04 §4): identity and cache partitions.
constexpr ULONG IDE_MAX_PARTITIONS = 20; // Partition0 (the whole disk) to Partition19
XBAPI STRING HalDiskModelNumber, HalDiskSerialNumber;
XBAPI ULONG HalDiskCachePartitionCount;

// ATA task file.
constexpr USHORT IDE_DATA = 0x1F0, IDE_ERROR = 0x1F1, IDE_FEATURES = 0x1F1, IDE_COUNT = 0x1F2, IDE_LBA0 = 0x1F3, IDE_LBA1 = 0x1F4, IDE_LBA2 = 0x1F5,
                 IDE_DRIVE = 0x1F6, IDE_STATUS = 0x1F7, IDE_COMMAND = 0x1F7, IDE_ALT_STATUS = 0x3F6, IDE_CONTROL = 0x3F6, IDE_BM_COMMAND = 0xFF60,
                 IDE_BM_STATUS = 0xFF62, IDE_BM_PRDT = 0xFF64;
constexpr UCHAR IDE_STATUS_ERR = 0x01, IDE_STATUS_DRQ = 0x08, IDE_STATUS_DF = 0x20, IDE_STATUS_DRDY = 0x40, IDE_STATUS_BSY = 0x80;

// Kinds of disk device: a FATX partition (or Partition0), a folder of the exFAT volume, the exFAT volume itself, and the whole disk.
enum : UCHAR { IDE_KIND_PARTITION, IDE_KIND_FOLDER, IDE_KIND_VOLUME, IDE_KIND_PHYSICAL };

namespace xk::hardware::ide {

// The channel (ide_channel.cpp).
void InitIdeChannel();
// A reset for the current request (spec/stock/29 §4): SRST of both devices, or with Dvd the DVD drive's DEVICE RESET; polled from the channel timer, then the
// request's StartIo again or STATUS_DISK_RESET_FAILED. At DISPATCH_LEVEL or below.
void StartIdeReset(bool Dvd);
#if XK_BOOT_SELFTEST
extern volatile ULONG KiTestIdeResets;                                // resets after which the request ran again
extern volatile ULONG KiTestForceDiskTimeouts, KiTestForceDvdTimeouts; // the next commands to take as timed out
extern volatile ULONG KiTestDvdTrayEmpty;                             // the DVD drive answers as one with an empty tray
#endif
void NTAPI StartIdePacket(PDEVICE_OBJECT DeviceObject, PIRP Irp);
void NTAPI StartNextIdePacket();
bool WaitForIdeStatus(UCHAR mask, UCHAR value, ULONG timeoutUs);
bool ProgramIdeDma(PVOID Buffer, ULONG Length);
UCHAR IdeCompletionStatus(PUCHAR BusMasterStatus);

// The hard disk (hard_disk.cpp, spec/stock/04 §4): size, addressing, security state, its devices.
void InitDisk();
extern ULONGLONG DiskLengthInSectors; // 64-bit: 48-bit drives (spec/oxos_internal/04_lba48.md)
extern BOOLEAN DiskSupportsLba48;     // the drive supports 48-bit addressing
extern BOOLEAN DiskSecurityUnlocked;
extern volatile UCHAR DiskLastStatus; // the disk's status register at its last start-up step (diagnostics)
void ComputeDiskPassword(PUCHAR Password); // the drive password from the IDENTIFY model and serial
void CountDiskPowerCycle();
// "Disk: WDC WD80EB-28CGH2", the model from IDENTIFY, when the disk answered; else an empty line.
void DiskModelLine(char *Line, ULONG Size);
// Creates a disk device of Kind over the byte range Start, Length.
NTSTATUS CreateDiskDevice(ULONG Number, LONGLONG Start, LONGLONG Length, PDEVICE_OBJECT *Out, UCHAR Kind = IDE_KIND_PARTITION);
PCSZ FolderOfPartition(PDEVICE_OBJECT Device); // "E", "C", ... for a folder partition, else nullptr

// The DVD drive (dvd_drive.cpp, spec/stock/04 §3), with the virtual disc driver's needs (storage/virtual_disc.cpp).
void InitDvdDrive();
// The tray has opened since the disc was mounted (set by the SMC's tray event): the next open of the disc mounts it afresh (io/file.cpp MountDevice).
extern volatile bool DvdMediaChanged;
// "Disc Read Error" was shown since the disc was last mounted (the launch then shows no second notice, spec/oxos_internal/36 §2).
bool DiscReadErrorShownSinceMount();
extern PDEVICE_OBJECT DvdDeviceObject;
PDEVICE_OBJECT WholeDiskDevice(); // the hard disk as one device (partition 0), or null without a disk: where a flush is sent
extern volatile ULONG DvdAbsentReason; // 0: a DVD drive; else why none was found (spec/oxos_internal/08 §1): CdRom0 then acts as an empty tray
void EmulatedDvdSecurityReply(const UCHAR *cdb, PUCHAR data, ULONG length, NTSTATUS *status, ULONG *got);
bool IsDvdSecurityCommand(const UCHAR *cdb, const UCHAR *data, ULONG length);

} // namespace xk::hardware::ide
