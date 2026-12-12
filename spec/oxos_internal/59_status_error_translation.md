# 59. Status-to-error translation: the whole stock table at no resident cost

Status: implemented 2026-12-11 (user: "build the lru cache with the errors we know about as pinned and then offload the rest into modules cache loaded
into lru when needed"). Code: `kernel/src/runtime/status.cpp` (the rules, the pinned table, the recent answers), `kernel/modules/status_errors.cpp` (the
full table, a kernel module, spec 43), `tools/gen_status_errors.py` (writes both tables). The stock kernel's rules and the shape of its table:
spec/stock/13 (`RtlNtStatusToDosError`).

## 1. What was wrong
Titles do not read the kernel's status codes: the libraries they are built with turn each one into a Windows error number through
`RtlNtStatusToDosError`, and the title's code tests that number.

| | Stock 4627 | OXOS before |
|---|---|---|
| Statuses with an error of their own, outside the ranges answered by rule | 611 (1 149 with their 0xD… forms) | 51 |
| Every other status | 317 (`ERROR_MR_MID_NOT_FOUND`) | 317 |

- 24 statuses that OXOS's own kernel uses had no pair, so a title saw 317 for them (0xC00000A3, the drive not ready, is 21 on stock; 0xC0000184 is 22).
- One pair was wrong: 0xC0000032 gave 1392, stock gives 1393.
- The whole table as resident data is 2 to 5 KB by its encoding, up to more than a page of every title's memory, for statuses nearly no call returns.

## 2. Where an answer comes from
In this order (`RtlNtStatusToDosError`); the first three need no disk and work at any IRQL:

| Step | Holds | Where | Size |
|---|---|---|---|
| 1. Rules (spec/stock/13) | bit 29 set: the status itself; 0x8007xxxx and, after the tables, 0xC001xxxx: the low 16 bits; 0xDxxxxxxx is looked up as 0xCxxxxxxx | code | |
| 2. Pinned | the 51 pairs of the earlier table, and every status that appears as a constant in the kernel's, the modules' or the shared sources, that the stock table knows and whose error fits 16 bits: 76 pairs on 2026-12-11 (the generator prints the count) | resident (`status_errors_pinned.inc`) | 4 bytes a pair |
| 3. Recent answers | the last 8 answers that came from the full table | resident (`RecentErrors`) | 96 bytes |
| 4. The full table | all 611 pairs, as 101 runs of statuses that follow one another {first, count, where its errors start} and their errors in 16 bits (0xFFFF: the status itself); the run is found by halving | the kernel modules image (`status_errors_all.inc`): on the disk while a title runs | 2 030 bytes of the image |

- **A pinned pair** is 4 bytes: the status as 16 bits (its two top bits and its low 14 bits; the bits between are zero in every pinned status, which the
  generator checks) and the error (0xFFFF: the status itself, for 0x80000001). Statuses that are their own error and were not in the earlier table (the
  exception codes) are in the full table only.
- **A recent answer** is {first status, last status, error}. For a status the table has, first = last. For one it does not have, the answer is 317 for the
  whole gap between its two neighbours in the table, so a run of unknown statuses takes one entry and one read.
- **The order of the recent answers** is their age: one that is used moves to the front; a new one goes to the front and the last one (the least recently
  used) drops off. An answer that another thread kept in the meantime is not kept twice.

## 3. Reading the full table
A status that steps 1 to 3 do not answer, at PASSIVE_LEVEL: the kernel modules are mapped from their cache file (`LoadKernelModules`, spec 43 §3),
`FindStatusError(Status, &First, &Last)` gives the error and the range it holds for, the modules are unmapped, the answer goes among the recent ones.

| Case | Answer | Kept as a recent answer |
|---|---|---|
| Read | the stock error, or 317 for a status the table does not have | yes |
| Above PASSIVE_LEVEL (the read would have to wait) | 317 | no |
| No kernel modules: no cache file (after a format, until the next cold boot writes it; spec 43 §3), or no memory for the image | 317 | no |
| The calling thread is itself loading the modules | 317 | no |

- The read takes the image's pages, its page table and the file's buffer (about 17 pages) from the title's free memory for the length of the lookup.
- The thread is in a critical region from the mapping to the unmapping: it cannot be suspended with the modules mapped.

## 4. Threads
- The recent answers are read and reordered with interrupts off: any thread, any IRQL.
- Threads that need the full table at the same time share one mapping of the modules, which the last of them unmaps; they map and unmap it one at a
  time, in the order they asked (spec 43 §3).

## 5. Deviation from the stock kernel
Above PASSIVE_LEVEL a status that is neither pinned nor among the recent answers gives 317, where the stock kernel gives its error (conformance check
`rtl.status_to_error.raised_irql`). Asked once at PASSIVE_LEVEL, it is answered above it too while it stays among the recent answers.

## 6. Measuring how the answers come
Serial builds (`SERIAL=1`) count them:
- at each read: `status: c0000135 read from the kernel modules: 126 (the answer for c0000135-c0000135)`;
- when a title ends (`HalReturnToFirmware`): `status: translations: N pinned or by rule, N recent, N read from the kernel modules, N not readable`.

The number of recent answers (`RECENT_COUNT`, 8) and the pinned list are to be judged from those lines over a set of titles.

## 7. The data
The pairs are numbers the stock kernel answered: the conformance title asks it every status of 17 high words (1 114 112 statuses) and writes down each
answer that is not 317 (`tests/conformance_title/stock_status_to_error.txt`: 197 755 statuses, the ranges answered by rule as one line each;
`make -C kernel conformance_reference`). `tools/gen_status_errors.py` makes both tables from that file; run it again when the kernel starts to return a
status it did not return before (the status moves from the full table to the pinned one). `dmca_compliance.md` §5 lists the table.

## 8. Tests
| Test | Checks |
|---|---|
| `tests/unit/test_status_errors.cpp` | every line of the stock list is answered; pinned statuses and the rules map no modules; the least recently used answer is evicted and a used one is kept; a gap is one answer; nothing is read at a raised IRQL or without the modules, and neither failure is remembered; every mapping is given back |
| `rtl.status_to_error.sweep`, `.samples` (conformance title) | all 1 114 112 swept answers are the stock kernel's (their SHA-1), and the list of statuses with an error of their own has no difference |
| `rtl.status_to_error.threads` | six threads ask the same 64 statuses (16 pinned, 36 only in the full table, 7 in no table, 5 by rule), each in another order: three above the title's priority that sleep 1 ms after every question (768 questions), so each wakes on a clock tick in the middle of another thread's lookup, and three that ask without a pause until those are done. All six end and no answer is wrong, as on stock. A kernel that maps the modules without the lock and the count of §4 ends in an access violation in this check, and one with a lock that is tried again every millisecond leaves a thread waiting past the check's 60 s (both tried, 2026-12-11) |
| `rtl.status_to_error.raised_irql` | §5: the one expected difference |
| `make -C kernel test_memory` | a title's pages are what they were |
