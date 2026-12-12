// A thread that ends with a request still with a driver (spec/stock/07 "Termination", spec/stock/11 §3): it waits for the request, and the request's
// completion reaches it, where OXOS used to let the thread go and deliver the completion to a thread that no longer ran.
#include "kernel_test.h"
#include <io/io.h>

#include <atomic>

using namespace xk;

namespace {
PIRP HeldRequest;                 // the request the device keeps
IO_STATUS_BLOCK HeldStatus;       // its status block
UCHAR HeldBuffer[512];            // its buffer
PDEVICE_OBJECT HoldingDevice;     // a device whose reads stay pending until the test completes them
std::atomic<bool> RequestSent;    // the thread has sent its request

NTSTATUS NTAPI HoldRequest(PDEVICE_OBJECT, PIRP Irp) {
    IoMarkIrpPending(Irp);
    HeldRequest = Irp;
    return STATUS_PENDING;
}
NTSTATUS NTAPI RefuseRequest(PDEVICE_OBJECT, PIRP Irp) {
    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    IofCompleteRequest(Irp, 0);
    return STATUS_INVALID_DEVICE_REQUEST;
}
DRIVER_OBJECT HoldingDriver = {nullptr, nullptr, nullptr,
                               {RefuseRequest, RefuseRequest, HoldRequest, RefuseRequest, RefuseRequest, RefuseRequest, RefuseRequest, RefuseRequest,
                                RefuseRequest, RefuseRequest, RefuseRequest, RefuseRequest, RefuseRequest, RefuseRequest}};

// The thread: one read to the device, left pending, then the thread ends.
void NTAPI SendAndEnd(PVOID) {
    LARGE_INTEGER offset = {};
    PIRP irp = IoBuildAsynchronousFsdRequest(IRP_MJ_READ, HoldingDevice, HeldBuffer, sizeof(HeldBuffer), &offset, &HeldStatus);
    io::QueueThreadIrp(irp);
    IofCallDriver(HoldingDevice, irp);
    RequestSent = true;
}
void NTAPI SendAndEndSystemRoutine(PVOID routine, PVOID context) {
    ((void(NTAPI *)(PVOID))routine)(context);
    PsTerminateSystemThread(STATUS_SUCCESS);
}
} // namespace

// An ending thread waits for its outstanding request.
TEST(ThreadRequests, EndingThreadWaits) {
    ASSERT_EQ(IoCreateDevice(&HoldingDriver, 0, nullptr, FILE_DEVICE_DISK, FALSE, &HoldingDevice), STATUS_SUCCESS);
    HoldingDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    HeldStatus.Status = (NTSTATUS)0x5555;
    HANDLE h;
    ASSERT_EQ(PsCreateSystemThreadEx(&h, 0, 0x3000, 0, nullptr, (PVOID)SendAndEnd, nullptr, FALSE, FALSE, SendAndEndSystemRoutine), STATUS_SUCCESS);
    PVOID thread;
    ASSERT_EQ(ObReferenceObjectByHandle(h, nullptr, &thread), STATUS_SUCCESS);
    LARGE_INTEGER wait;
    wait.QuadPart = -10000LL * 350;
    EXPECT_EQ(KeWaitForSingleObject(thread, Executive, KernelMode, FALSE, &wait), STATUS_TIMEOUT) << "the thread ended with its request outstanding";
    ASSERT_TRUE(RequestSent);
    ASSERT_NE(HeldRequest, nullptr);
    EXPECT_EQ(HeldRequest->Cancel, TRUE) << "the ending thread marks its requests";

    HeldRequest->IoStatus.Status = STATUS_SUCCESS;
    HeldRequest->IoStatus.Information = sizeof(HeldBuffer);
    IofCompleteRequest(HeldRequest, 0);
    wait.QuadPart = -10000LL * 2000;
    EXPECT_EQ(KeWaitForSingleObject(thread, Executive, KernelMode, FALSE, &wait), STATUS_SUCCESS) << "the completion lets the thread end";
    EXPECT_EQ(HeldStatus.Status, STATUS_SUCCESS) << "and reached its status block";
    EXPECT_EQ(HeldStatus.Information, sizeof(HeldBuffer));
    ObfDereferenceObject(thread);
    NtClose(h);
    IoDeleteDevice(HoldingDevice);
}
