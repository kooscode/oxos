// The file system's shared/exclusive volume lock. Pure logic on plain pointers and counters, so the kernel (filesystems/hddfs/volume.cpp, which wraps it
// in dispatcher waits and the priority floor) and host tests compile the same code.
//
// Rules: up to MaxShared readers hold the lock together; a writer holds it alone. Waiters are served strictly in arrival order: a reader that arrives while
// anybody is queued waits behind them (so a stream of readers never starves a writer), and a contiguous run of readers at the head of the queue is granted
// together as soon as the state allows it. The caller serialises every call (the kernel at DISPATCH_LEVEL on the single processor).
#pragma once

namespace xk::filesystems {

struct HDDFS_RWWAITER {
    HDDFS_RWWAITER *Next;
    bool Writer;
    void *Thread; // the waiting thread (opaque to the lock logic)
};

struct HDDFS_RWLOCK {
    unsigned Readers;   // current shared holders
    bool Writer;        // currently held exclusive
    unsigned MaxShared; // maximum concurrent shared holders (bounded by cache pages so readers cannot deadlock on cache blocks)
    HDDFS_RWWAITER *Head;
    HDDFS_RWWAITER *Tail;
};

// Takes the lock immediately when uncontended and compatible with current holders. Returns false when the caller must queue (RwQueue) and wait.
static inline bool RwTryAcquire(HDDFS_RWLOCK &L, bool Writer) {
    if (L.Head)
        return false;
    if (Writer) {
        if (L.Writer || L.Readers)
            return false;
        L.Writer = true;
        return true;
    }
    if (L.Writer || L.Readers >= L.MaxShared)
        return false;
    L.Readers++;
    return true;
}

static inline void RwQueue(HDDFS_RWLOCK &L, HDDFS_RWWAITER *W) {
    W->Next = nullptr;
    if (L.Tail)
        L.Tail->Next = W;
    else
        L.Head = W;
    L.Tail = W;
}

// Grants the lock to waiters at the head of the queue while the state allows it. Grant(W) is invoked once per granted waiter with the lock state already
// updated; W must not be accessed after Grant(W) returns (the woken waiter may immediately leave its stack frame).
template <class GRANT>
static inline void RwGrantNext(HDDFS_RWLOCK &L, GRANT Grant) {
    while (HDDFS_RWWAITER *w = L.Head) {
        if (w->Writer) {
            if (L.Writer || L.Readers)
                break;
            L.Writer = true;
        } else {
            if (L.Writer || L.Readers >= L.MaxShared)
                break;
            L.Readers++;
        }
        L.Head = w->Next;
        if (!L.Head)
            L.Tail = nullptr;
        Grant(w);
    }
}

static inline void RwReleaseShared(HDDFS_RWLOCK &L) {
    L.Readers--;
}

static inline void RwReleaseExclusive(HDDFS_RWLOCK &L) {
    L.Writer = false;
}

} // namespace xk::filesystems
