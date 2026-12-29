// A temporary priority floor for threads holding the file system lock. Pure logic on any thread type with Priority, BasePriority and PriorityDecrement
// (signed char), so the kernel (core/thread.cpp, on KTHREAD) and host tests compile the same code.
//
// Why: the file system lock is held across disk waits and handed to queued waiters without a boost. An owner whose priority has decayed stands behind a
// spinning thread of the same priority for up to two quanta while holding the lock and stalling the disk and other file requests.
//
// How: the floor raises BasePriority as well as Priority. Every path that lowers a priority (quantum end, wake-up decay, yield) clamps at BasePriority, so
// the floor holds without extra scheduler hooks. What is restored on release is what the thread had when the floor was applied, unless the title changed the
// thread's priorities meanwhile (KeSetPriorityThread, KeSetBasePriorityThread and KeSetPriorityProcess call Suspend before and Resume after their change).
// Real-time threads (priority 16 and up) are untouched, and a thread already at or above the floor keeps its priorities.
#pragma once

namespace xk::core {

struct PRIORITY_FLOOR {
    void *Thread;        // the thread the floor belongs to; nullptr = free
    unsigned long Depth; // nested Enter calls of that thread not yet matched by Leave
    bool Raised;         // the thread's priorities are raised now (SavedPriority and SavedBase hold the originals)
    signed char Level;   // the floor level
    signed char SavedPriority;
    signed char SavedBase;
    unsigned long Busy;  // Enter calls refused because another thread held this slot
};

// SetPriority(Thread, Priority) changes the current priority the way the scheduler does (ready list position, preemption); caller is at DISPATCH_LEVEL.

template <class THREAD, class SETPRIORITY>
static inline void PriorityFloorRaise(PRIORITY_FLOOR &F, THREAD *T, SETPRIORITY SetPriority) {
    if (T->Priority >= 16 || (T->Priority >= F.Level && T->BasePriority >= F.Level))
        return; // real-time, or already at or above the level: untouched
    F.SavedPriority = T->Priority;
    F.SavedBase = T->BasePriority;
    F.Raised = true;
    if (T->BasePriority < F.Level)
        T->BasePriority = F.Level;
    if (T->Priority < F.Level)
        SetPriority(T, F.Level);
}

// Put the floor on T (lock handed to it, or taken directly). A second call by the same thread nests; another thread's floor is never replaced.
template <class THREAD, class SETPRIORITY>
static inline void PriorityFloorEnter(PRIORITY_FLOOR &F, THREAD *T, signed char Level, SETPRIORITY SetPriority) {
    if (F.Thread == T) {
        F.Depth++;
        return;
    }
    if (F.Thread) {
        F.Busy++;
        return;
    }
    F.Thread = T;
    F.Depth = 1;
    F.Raised = false;
    F.Level = Level;
    PriorityFloorRaise(F, T, SetPriority);
}

// Enter unless T already carries this floor (the hand-over already raised it): the owner's own call after waking.
template <class THREAD, class SETPRIORITY>
static inline void PriorityFloorEnsure(PRIORITY_FLOOR &F, THREAD *T, signed char Level, SETPRIORITY SetPriority) {
    if (F.Thread != T)
        PriorityFloorEnter(F, T, Level, SetPriority);
}

// Restore what the floor changed.
template <class THREAD, class SETPRIORITY>
static inline void PriorityFloorUnraise(PRIORITY_FLOOR &F, THREAD *T, SETPRIORITY SetPriority) {
    if (!F.Raised)
        return;
    F.Raised = false;
    T->BasePriority = F.SavedBase;
    T->PriorityDecrement = 0; // any boost decrement on the raised thread was against the floor's base
    SetPriority(T, F.SavedPriority);
}

// Matching end of Enter. No-op for a thread that does not own this slot.
template <class THREAD, class SETPRIORITY>
static inline void PriorityFloorLeave(PRIORITY_FLOOR &F, THREAD *T, SETPRIORITY SetPriority) {
    if (F.Thread != T)
        return;
    if (--F.Depth)
        return;
    PriorityFloorUnraise(F, T, SetPriority);
    F.Thread = nullptr;
}

// Around a priority change made to T by a title or process update: expose the thread's real priorities for the change, then re-apply the floor.
template <class THREAD, class SETPRIORITY>
static inline void PriorityFloorSuspend(PRIORITY_FLOOR &F, THREAD *T, SETPRIORITY SetPriority) {
    if (F.Thread == T)
        PriorityFloorUnraise(F, T, SetPriority);
}

template <class THREAD, class SETPRIORITY>
static inline void PriorityFloorResume(PRIORITY_FLOOR &F, THREAD *T, SETPRIORITY SetPriority) {
    if (F.Thread == T && !F.Raised)
        PriorityFloorRaise(F, T, SetPriority);
}

// The thread is terminating: release the slot without modifying the dying thread.
template <class THREAD>
static inline void PriorityFloorEnded(PRIORITY_FLOOR &F, THREAD *T) {
    if (F.Thread == T) {
        F.Thread = nullptr;
        F.Depth = 0;
        F.Raised = false;
    }
}

// The base priority a thread actually has (for queries): the saved value while the floor is active.
template <class THREAD>
static inline signed char PriorityFloorRealBase(const PRIORITY_FLOOR &F, const THREAD *T) {
    return F.Thread == T && F.Raised ? F.SavedBase : T->BasePriority;
}

// A fixed set of floor slots for a shared/exclusive lock with multiple concurrent holders. Slots never move, so a pointer stays valid until Leave or Ended.
template <unsigned N>
struct PRIORITY_FLOOR_SET {
    PRIORITY_FLOOR Slot[N];
    unsigned long Busy; // Enter calls that found no free slot
};

template <unsigned N, class THREAD>
static inline PRIORITY_FLOOR *PriorityFloorFind(PRIORITY_FLOOR_SET<N> &S, const THREAD *T) {
    for (unsigned i = 0; i < N; i++) {
        if (S.Slot[i].Thread == T)
            return &S.Slot[i];
    }
    return nullptr;
}

template <unsigned N, class THREAD>
static inline PRIORITY_FLOOR *PriorityFloorTake(PRIORITY_FLOOR_SET<N> &S, const THREAD *T) {
    PRIORITY_FLOOR *freeSlot = nullptr;
    for (unsigned i = 0; i < N; i++) {
        if (S.Slot[i].Thread == T)
            return &S.Slot[i];
        if (!S.Slot[i].Thread && !freeSlot)
            freeSlot = &S.Slot[i];
    }
    if (!freeSlot)
        S.Busy++;
    return freeSlot;
}

} // namespace xk::core
