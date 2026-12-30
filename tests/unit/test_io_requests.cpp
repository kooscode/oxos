// The I/O manager as drivers linked into titles meet it (spec/stock/11 §2, §3, §5): what IofCompleteRequest does with each stack location and with a
// request completed twice, which services leave the completion to the caller, how a deleted device is unloaded, and that a synchronous wait is not
// ended by an alert.
#include "kernel_test.h"
#include <io/io.h>
#include <kernel_modules/kernel_modules.h>

namespace host { // host/stubs.cpp
extern unsigned long KernelModuleLoads; // times the modules were mapped
extern unsigned long KernelModuleUsers; // users that have them mapped now
extern bool KernelModulesMissing;       // the modules cannot be mapped (no cache file)
extern NTSTATUS UDFMountStatus;         // what the UDF module's mount answers
} // namespace host

using namespace xk;

namespace {

// --- A test device: opens and closes succeed, everything else goes to the routine the test sets.

NTSTATUS NTAPI Succeed(PDEVICE_OBJECT, PIRP Irp) {
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IofCompleteRequest(Irp, 0);
    return STATUS_SUCCESS;
}

PDRIVER_DISPATCH TestRequest = Succeed; // reads, device controls and the rest
UCHAR SeenMajor;                        // the major function the last request reached the device with
PIRP Kept;                              // a request a routine left with the test
SHARE_ACCESS Shares;                    // the opens of the test devices, as a file system keeps them

NTSTATUS NTAPI Dispatch(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    UCHAR major = stack->MajorFunction;
    if (major == IRP_MJ_CREATE) // the file object gets the access it asked for, as a file system's open gives it
        IoSetShareAccess(stack->Parameters.Create.DesiredAccess, stack->Parameters.Create.ShareAccess, stack->FileObject, &Shares);
    if (major == IRP_MJ_CREATE || major == IRP_MJ_CLOSE || major == IRP_MJ_CLEANUP)
        return Succeed(DeviceObject, Irp);
    SeenMajor = major;
    return TestRequest(DeviceObject, Irp);
}

// Keeps the request, marked pending: the test completes it.
NTSTATUS NTAPI KeepMarked(PDEVICE_OBJECT, PIRP Irp) {
    IoMarkIrpPending(Irp);
    Kept = Irp;
    return STATUS_PENDING;
}

// Keeps the request and says it is pending without marking it.
NTSTATUS NTAPI KeepUnmarked(PDEVICE_OBJECT, PIRP Irp) {
    Kept = Irp;
    return STATUS_PENDING;
}

// Marks the request pending, completes it, and says it succeeded at once.
NTSTATUS NTAPI CompleteMarked(PDEVICE_OBJECT, PIRP Irp) {
    IoMarkIrpPending(Irp);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 9;
    IofCompleteRequest(Irp, 0);
    return STATUS_SUCCESS;
}

DRIVER_OBJECT TestDriver = {nullptr, nullptr, nullptr,
                            {Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch,
                             Dispatch, Dispatch}};

// A device of TestDriver: named (it can be opened), or not.
PDEVICE_OBJECT MakeDevice(const char *Name, PDRIVER_OBJECT Driver = &TestDriver, CCHAR StackSize = 1) {
    OBJECT_STRING name = {Name ? (USHORT)strlen(Name) : (USHORT)0, Name ? (USHORT)strlen(Name) : (USHORT)0, (PCHAR)Name};
    PDEVICE_OBJECT device = nullptr;
    EXPECT_EQ(IoCreateDevice(Driver, 0, Name ? &name : nullptr, 0x22 /* FILE_DEVICE_UNKNOWN */, FALSE, &device), STATUS_SUCCESS);
    if (device) {
        device->StackSize = StackSize;
        device->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    return device;
}

HANDLE OpenDevice(const char *Name, ULONG Options) {
    OBJECT_STRING name = {(USHORT)strlen(Name), (USHORT)strlen(Name), (PCHAR)Name};
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK iosb;
    HANDLE handle = nullptr;
    EXPECT_EQ(NtOpenFile(&handle, FILE_READ_DATA | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, Options), STATUS_SUCCESS);
    return handle;
}

// A request of StackSize locations that ends as a close does (copied to its status block, not freed): it can be looked at after its completion.
PIRP MakeRequest(CCHAR StackSize, PIO_STATUS_BLOCK Iosb) {
    PIRP irp = IoAllocateIrp(StackSize);
    irp->Flags = IRP_CLOSE_OPERATION;
    irp->UserIosb = Iosb;
    PIO_STACK_LOCATION top = IoGetNextIrpStackLocation(irp);
    top->MajorFunction = IRP_MJ_READ;
    top->Parameters.Read.Length = 512;
    return irp;
}

// --- Completion routines

ULONG RoutineCalls;                 // how often the routine ran
PDEVICE_OBJECT RoutineDevice;       // the device it was given
bool RoutineSawLocationKept;        // its location kept MajorFunction, DeviceObject and the routine, and lost Parameters, FileObject and Control
PDEVICE_OBJECT LowerDevice;         // the device below the upper one

NTSTATUS NTAPI CountRoutine(PDEVICE_OBJECT DeviceObject, PIRP, PVOID) {
    RoutineCalls++;
    RoutineDevice = DeviceObject;
    return STATUS_SUCCESS;
}

// Looks at the completed location and keeps the request.
NTSTATUS NTAPI KeepRoutine(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID) {
    RoutineCalls++;
    RoutineDevice = DeviceObject;
    PIO_STACK_LOCATION done = IoGetCurrentIrpStackLocation(Irp) - 1; // the location just completed: the request already names the one above
    RoutineSawLocationKept = done->MajorFunction == IRP_MJ_READ && done->DeviceObject == LowerDevice && done->CompletionRoutine == KeepRoutine &&
                             done->Parameters.Read.Length == 0 && done->FileObject == nullptr && done->Control == 0;
    return STATUS_MORE_PROCESSING_REQUIRED;
}

// The upper device passes the request down with KeepRoutine on it; the lower one completes it.
NTSTATUS NTAPI PassDown(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    if (DeviceObject == LowerDevice)
        return Succeed(DeviceObject, Irp);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, KeepRoutine, nullptr, true, true, false);
    return IofCallDriver(LowerDevice, Irp);
}

// --- Unloading

ULONG DeleteCalls; // how often a delete routine ran

void NTAPI NoteDelete(PDEVICE_OBJECT) {
    DeleteCalls++;
}

DRIVER_OBJECT DeletingDriver = {nullptr, NoteDelete, nullptr,
                                {Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch, Dispatch,
                                 Dispatch, Dispatch}};

LONG PointerCount(PVOID Object) {
    return OBJECT_TO_OBJECT_HEADER(Object)->PointerCount;
}

} // namespace

// A request completed a second time stops the kernel with MULTIPLE_IRP_COMPLETE_REQUESTS (0x44) and 0x330, as on the stock kernel.
TEST(IoRequests, SecondCompletionStops) {
    PDEVICE_OBJECT device = MakeDevice(nullptr);
    TestRequest = Succeed;
    IO_STATUS_BLOCK iosb = {};
    PIRP irp = MakeRequest(1, &iosb);
    IofCallDriver(device, irp);
    EXPECT_EQ(irp->CurrentLocation, irp->StackCount + 2) << "after the walk, one past the first completion stage";
    EXPECT_BUGCHECK(0x44, IofCompleteRequest(irp, 0));
    EXPECT_EQ(host::LastBugCheck[1], (uint32_t)(uintptr_t)irp);
    EXPECT_EQ(host::LastBugCheck[2], 0x330u);
    IoFreeIrp(irp);
    IoDeleteDevice(device);
}

// Something other than a request given to IofCompleteRequest stops the kernel the same way.
TEST(IoRequests, WrongTypeStops) {
    IO_STATUS_BLOCK iosb = {};
    PIRP irp = MakeRequest(1, &iosb);
    irp->Type = 5;
    EXPECT_BUGCHECK(0x44, IofCompleteRequest(irp, 0));
    irp->Type = 6;
    IoFreeIrp(irp);
}

// A routine asked for "on cancel" only is not run for a cancelled request: the stock kernel never reads that bit.
TEST(IoRequests, CancelBitIgnored) {
    PDEVICE_OBJECT device = MakeDevice(nullptr);
    TestRequest = Succeed;
    IO_STATUS_BLOCK iosb = {};
    PIRP irp = MakeRequest(1, &iosb);
    IoSetCompletionRoutine(irp, CountRoutine, nullptr, false, false, true);
    irp->Cancel = TRUE;
    RoutineCalls = 0;
    IofCallDriver(device, irp);
    EXPECT_EQ(RoutineCalls, 0u);
    IoFreeIrp(irp);
    IoDeleteDevice(device);
}

// A completed location keeps its major function, device and routine, so a routine can send the request down again as it is.
TEST(IoRequests, CompletedLocationKept) {
    PDEVICE_OBJECT upper = MakeDevice(nullptr, &TestDriver, 2);
    LowerDevice = MakeDevice(nullptr);
    IO_STATUS_BLOCK iosb = {};
    PIRP irp = MakeRequest(2, &iosb);
    RoutineCalls = 0;
    RoutineSawLocationKept = false;
    TestRequest = PassDown;
    IofCallDriver(upper, irp);
    EXPECT_EQ(RoutineCalls, 1u);
    EXPECT_TRUE(RoutineSawLocationKept);
    EXPECT_EQ(RoutineDevice, upper) << "the routine gets the device of the location above";
    // The routine kept the request: sent down again unchanged, it reaches the lower device as the read it was. Its Control was cleared, so the routine
    // is not run again, and the completion goes on to the top.
    SeenMajor = 0xFF;
    IofCallDriver(LowerDevice, irp);
    EXPECT_EQ(SeenMajor, IRP_MJ_READ);
    EXPECT_EQ(RoutineCalls, 1u);
    EXPECT_EQ(irp->CurrentLocation, irp->StackCount + 2);
    IoFreeIrp(irp);
    IoDeleteDevice(LowerDevice);
    IoDeleteDevice(upper);
}

// A device control is completed through the caller's APC, not left to the service: a driver that says pending without marking the request still
// completes it.
TEST(IoRequests, ControlNotDeferred) {
    PDEVICE_OBJECT device = MakeDevice("\\Device\\IoTestControl");
    HANDLE h = OpenDevice("\\Device\\IoTestControl", 0);
    TestRequest = KeepUnmarked;
    Kept = nullptr;
    IO_STATUS_BLOCK iosb = {(NTSTATUS)0x5555, 0};
    EXPECT_EQ(NtDeviceIoControlFile(h, nullptr, nullptr, nullptr, &iosb, 0x22000C, nullptr, 0, nullptr, 0), STATUS_PENDING);
    ASSERT_NE(Kept, nullptr);
    Kept->IoStatus.Status = STATUS_SUCCESS;
    Kept->IoStatus.Information = 7;
    IofCompleteRequest(Kept, 0);
    EXPECT_EQ(iosb.Status, STATUS_SUCCESS);
    EXPECT_EQ(iosb.Information, 7u);
    NtClose(h);
    IoDeleteDevice(device);
}

// A driver that marks a device control pending, completes it and returns success has it completed once.
TEST(IoRequests, ControlCompletedOnce) {
    PDEVICE_OBJECT device = MakeDevice("\\Device\\IoTestOnce");
    HANDLE h = OpenDevice("\\Device\\IoTestOnce", FILE_SYNCHRONOUS_IO_NONALERT);
    TestRequest = CompleteMarked;
    IO_STATUS_BLOCK iosb = {(NTSTATUS)0x5555, 0};
    EXPECT_EQ(NtDeviceIoControlFile(h, nullptr, nullptr, nullptr, &iosb, 0x22000C, nullptr, 0, nullptr, 0), STATUS_SUCCESS);
    EXPECT_EQ(iosb.Status, STATUS_SUCCESS);
    EXPECT_EQ(iosb.Information, 9u);
    NtClose(h);
    IoDeleteDevice(device);
}

// A device whose driver has a delete routine is left to that routine: the I/O manager drops no reference of its own.
TEST(IoRequests, DeleteRoutineOnly) {
    PDEVICE_OBJECT device = MakeDevice(nullptr, &DeletingDriver);
    ObfReferenceObject(device);
    LONG before = PointerCount(device);
    DeleteCalls = 0;
    IoDeleteDevice(device);
    EXPECT_EQ(DeleteCalls, 1u);
    EXPECT_EQ(PointerCount(device), before) << "the routine is the one to drop it";
    ObfDereferenceObject(device); // the creation's reference, as the routine would have
    ObfDereferenceObject(device); // the test's
}

// Without a delete routine the I/O manager drops the device's reference itself.
TEST(IoRequests, NoRoutineDereferences) {
    PDEVICE_OBJECT device = MakeDevice(nullptr);
    ObfReferenceObject(device);
    LONG before = PointerCount(device);
    IoDeleteDevice(device);
    EXPECT_EQ(PointerCount(device), before - 1);
    ObfDereferenceObject(device);
}

// A synchronous read on a handle opened for alertable I/O is not ended by an alert: it waits for its request.
TEST(IoRequests, AlertKeepsWaiting) {
    PDEVICE_OBJECT device = MakeDevice("\\Device\\IoTestAlert");
    HANDLE h = OpenDevice("\\Device\\IoTestAlert", FILE_SYNCHRONOUS_IO_ALERT);
    TestRequest = KeepMarked;
    Kept = nullptr;
    static UCHAR buffer[16];
    static IO_STATUS_BLOCK iosb;
    static volatile NTSTATUS result;
    static volatile bool done;
    done = false;
    PKTHREAD reader = Spawn([&] {
        LARGE_INTEGER at = {};
        result = NtReadFile(h, nullptr, nullptr, nullptr, &iosb, buffer, sizeof(buffer), &at);
        done = true;
    });
    for (int i = 0; i < 100 && !Kept; i++)
        SleepMs(10);
    ASSERT_NE(Kept, nullptr) << "the read ended with " << std::hex << result << " before it reached the device: done " << done;
    KeAlertThread(reader, KernelMode);
    SleepMs(100);
    EXPECT_FALSE(done) << "the alert ended the read's wait";
    Kept->IoStatus.Status = STATUS_SUCCESS;
    Kept->IoStatus.Information = 3;
    IofCompleteRequest(Kept, 0);
    Join(reader);
    EXPECT_TRUE(done);
    EXPECT_EQ(result, STATUS_SUCCESS);
    EXPECT_EQ(iosb.Information, 3u);
    NtClose(h);
    IoDeleteDevice(device);
}

// --- Mounting a disc (filesystems/mount.cpp)

// A disc XDVDFS does not recognise maps the kernel modules for UDF: given back when it is not UDF either, kept from the first DVD-video on.
TEST(Mount, UDFOnDemand) {
    DEVICE_OBJECT drive = {};
    auto mount = [&] {
        return io::RegisteredFileSystems.CdRom(&drive);
    };
    unsigned long users = host::KernelModuleUsers, loads = host::KernelModuleLoads;
    host::KernelModulesMissing = true;
    EXPECT_EQ(mount(), STATUS_UNRECOGNIZED_VOLUME) << "no cache file: not recognised";
    kernel_modules::LoadLackedMemory = true;
    EXPECT_EQ(mount(), STATUS_INSUFFICIENT_RESOURCES) << "no memory: the next open tries again";
    kernel_modules::LoadLackedMemory = false;
    host::KernelModulesMissing = false;
    host::UDFMountStatus = STATUS_UNRECOGNIZED_VOLUME;
    EXPECT_EQ(mount(), STATUS_UNRECOGNIZED_VOLUME) << "a data disc";
    EXPECT_EQ(host::KernelModuleLoads, loads + 1);
    EXPECT_EQ(host::KernelModuleUsers, users) << "the modules are given back";

    host::UDFMountStatus = STATUS_SUCCESS;
    EXPECT_EQ(mount(), STATUS_SUCCESS) << "a DVD-video";
    EXPECT_EQ(host::KernelModuleUsers, users + 1) << "the modules stay";
    host::UDFMountStatus = STATUS_UNRECOGNIZED_VOLUME;
    EXPECT_EQ(mount(), STATUS_UNRECOGNIZED_VOLUME) << "a data disc after it";
    EXPECT_EQ(host::KernelModuleLoads, loads + 2) << "with the modules that are mapped";
    EXPECT_EQ(host::KernelModuleUsers, users + 1);
    kernel_modules::UnloadKernelModules(); // the DVD-video's use, which ends with a quick reboot
}
