// Object manager (spec/stock/10): headers, handle table, namespace, directories and symbolic links. The Ob "lock" is DISPATCH_LEVEL, as in the reference.
#include <objects/objects.h>
#include <io/io.h> // NtOpenFile: a title's path link opens its folder (spec/stock/26 §3)
#include <diagnostics/diagnostics.h>
#include <arch/arch.h>
#include <runtime/runtime.h>

// Exported variables: outside the namespace, with the names titles import.
OBJECT_HANDLE_TABLE ObpObjectHandleTable; // the one handle table (ordinal 245)

namespace xk::objects {

static KEVENT DefaultWaitObject; // waiting on a non-waitable object completes at once

XBAPI OBJECT_TYPE ObDirectoryObjectType = {ExAllocatePoolWithTag, ExFreePool, nullptr, nullptr, nullptr, &DefaultWaitObject, 'eriD'};
static void NTAPI DeleteSymbolicLink(PVOID Object);
XBAPI OBJECT_TYPE ObSymbolicLinkObjectType = {ExAllocatePoolWithTag, ExFreePool, nullptr, DeleteSymbolicLink, nullptr, &DefaultWaitObject, 'bmyS'};

static POBJECT_DIRECTORY RootDirectoryObject, DosDevicesDirectoryObject, Win32NamedObjectsDirectoryObject;
static PVOID DosDevicesDriveLetterMap[26]; // "\??\X:" fast path

volatile ULONG TraceSymbolicLink; // diagnostics: step lines for one call (set by the caller)
#define OB_STEP(...) do { if (TraceSymbolicLink) XK_SERIAL(__VA_ARGS__); } while (0)

PVOID GetWaitableObject(PVOID Object) {
    PVOID d = OBJECT_TO_OBJECT_HEADER(Object)->Type->DefaultObject;
    return (LONG)d >= 0 ? (UCHAR *)Object + (ULONG)d : d;
}

// --- Handle table: RootTable[h >> 8][(h & 0xFC) / 4]; free entries hold the next free handle | 1.

static PVOID *HandleEntry(ULONG h) {
    return &ObpObjectHandleTable.RootTable[h >> 8][(h & 0xFC) >> 2];
}

static bool ExtendHandleTable() {
    auto sub = (PVOID *)ExAllocatePoolWithTag(64 * sizeof(PVOID), 'tHbO');
    if (!sub)
        return false;
    ULONG next = (ULONG)ObpObjectHandleTable.NextHandleNeedingPool;
    if ((next & 0x7FF) == 0 && next != 0) { // root table full: grow it by 8 slots
        ULONG slots = next >> 8;
        auto root = (PVOID **)ExAllocatePoolWithTag((slots + 8) * sizeof(PVOID), 'rHbO');
        if (!root) {
            ExFreePool(sub);
            return false;
        }
        for (ULONG i = 0; i < slots; i++)
            root[i] = ObpObjectHandleTable.RootTable[i];
        if (ObpObjectHandleTable.RootTable != ObpObjectHandleTable.BuiltinRootTable)
            ExFreePool(ObpObjectHandleTable.RootTable);
        ObpObjectHandleTable.RootTable = root;
    }
    ObpObjectHandleTable.RootTable[next >> 8] = sub;
    for (ULONG i = 0; i < 63; i++)
        sub[i] = (PVOID)((next + (i + 1) * 4) | 1);
    sub[63] = (PVOID)0xFFFFFFFF;
    if (next == 0) { // handle 0 is never handed out
        ObpObjectHandleTable.FirstFreeTableEntry = (LONG)sub[0];
        sub[0] = nullptr;
    } else {
        ObpObjectHandleTable.FirstFreeTableEntry = (LONG)(next | 1);
    }
    ObpObjectHandleTable.NextHandleNeedingPool = (HANDLE)(next + 0x100);
    return true;
}

// At DISPATCH_LEVEL. The handle takes over one object reference from the caller.
static HANDLE CreateObjectHandle(PVOID Object) {
    if (ObpObjectHandleTable.FirstFreeTableEntry == -1 && !ExtendHandleTable())
        return nullptr;
    ULONG h = (ULONG)ObpObjectHandleTable.FirstFreeTableEntry & ~1u;
    PVOID *entry = HandleEntry(h);
    ObpObjectHandleTable.FirstFreeTableEntry = (LONG)*entry;
    *entry = Object;
    ObpObjectHandleTable.HandleCount++;
    OBJECT_TO_OBJECT_HEADER(Object)->HandleCount++;
    return (HANDLE)h;
}

static PVOID LookupHandle(HANDLE Handle) {
    ULONG h = (ULONG)Handle & ~3u;
    if (h >= (ULONG)ObpObjectHandleTable.NextHandleNeedingPool)
        return nullptr;
    PVOID o = *HandleEntry(h);
    return (o && !((ULONG)o & 1)) ? o : nullptr;
}

static PVOID RemoveHandle(HANDLE Handle) {
    PVOID o = LookupHandle(Handle);
    if (o) {
        ULONG h = (ULONG)Handle & ~3u;
        *HandleEntry(h) = (PVOID)ObpObjectHandleTable.FirstFreeTableEntry;
        ObpObjectHandleTable.FirstFreeTableEntry = (LONG)(h | 1);
        ObpObjectHandleTable.HandleCount--;
    }
    return o;
}

// --- References

XBAPI void FASTCALL ObfReferenceObject(PVOID Object) {
    __atomic_add_fetch(&OBJECT_TO_OBJECT_HEADER(Object)->PointerCount, 1, __ATOMIC_SEQ_CST);
}

// Diagnostics (serial builds): name of a named object, for the integrity checks below.
static void ReportObject(const char *What, PVOID Object, PVOID Caller) {
#if XK_DEBUG_SERIAL
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(Object);
    const char *name = "";
    USHORT len = 0;
    if (h->Flags & OB_FLAG_NAMED_OBJECT) {
        POBJECT_HEADER_NAME_INFO n = OBJECT_HEADER_TO_NAME_INFO(h);
        name = n->Name.Buffer ? n->Name.Buffer : "";
        len = n->Name.Length < 40 ? n->Name.Length : 40;
    }
    XK_SERIAL("*** ob: %s: object %p '%.*s' type %p flags %#x pointers %ld handles %ld, caller %p\n", What, Object, (int)len, name, h->Type, h->Flags,
              h->PointerCount, h->HandleCount, Caller);
#else
    (void)What, (void)Object, (void)Caller;
#endif
}

XBAPI void FASTCALL ObfDereferenceObject(PVOID Object) {
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(Object);
    LONG left = __atomic_sub_fetch(&h->PointerCount, 1, __ATOMIC_SEQ_CST);
    if (left < 0)
        ReportObject("reference count below zero", Object, __builtin_return_address(0));
    if (left != 0)
        return;
    if (h->Flags & OB_FLAG_ATTACHED_OBJECT) { // still linked into a directory: freeing it corrupts the hash chain
        ReportObject("freeing an object still in a directory (kept)", Object, __builtin_return_address(0));
        return;
    }
    if (h->Type->DeleteProcedure)
        h->Type->DeleteProcedure(Object);
    h->Type->FreeProcedure((h->Flags & OB_FLAG_NAMED_OBJECT) ? (PVOID)OBJECT_HEADER_TO_NAME_INFO(h) : (PVOID)h);
}

XBAPI NTSTATUS NTAPI ObReferenceObjectByPointer(PVOID Object, POBJECT_TYPE ObjectType) {
    if (ObjectType && OBJECT_TO_OBJECT_HEADER(Object)->Type != ObjectType)
        return STATUS_OBJECT_TYPE_MISMATCH;
    ObfReferenceObject(Object);
    return STATUS_SUCCESS;
}

XBAPI NTSTATUS NTAPI ObReferenceObjectByHandle(HANDLE Handle, POBJECT_TYPE ObjectType, PVOID *ReturnedObject) {
    *ReturnedObject = nullptr;
    if (Handle == NtCurrentThread()) {
        if (ObjectType && ObjectType != &PsThreadObjectType)
            return STATUS_OBJECT_TYPE_MISMATCH;
        PVOID t = KiPcr.PrcbData.CurrentThread;
        ObfReferenceObject(t);
        *ReturnedObject = t;
        return STATUS_SUCCESS;
    }
    KIRQL old = KeRaiseIrqlToDpcLevel();
    PVOID o = LookupHandle(Handle);
    if (o)
        ObfReferenceObject(o);
    KfLowerIrql(old);
    if (!o)
        return STATUS_INVALID_HANDLE;
    if (ObjectType && OBJECT_TO_OBJECT_HEADER(o)->Type != ObjectType) {
        ObfDereferenceObject(o);
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    *ReturnedObject = o;
    return STATUS_SUCCESS;
}

// --- Namespace

static ULONG ComputeHashIndex(const OBJECT_STRING *name) {
    ULONG h = 0;
    for (USHORT i = 0; i < name->Length; i++) {
        UCHAR c = (UCHAR)name->Buffer[i];
        if (c < 0x80)
            h = h * 3 + (c | 0x20) + (h >> 1);
    }
    return h % OB_NUMBER_HASH_BUCKETS;
}

static int DriveLetterIndex(const OBJECT_STRING *name) {
    if (name->Length != 2 || name->Buffer[1] != ':')
        return -1;
    int c = toupper(name->Buffer[0]);
    return (c >= 'A' && c <= 'Z') ? c - 'A' : -1;
}

// Find `element` in `dir`; with `follow`, a symbolic link resolves to its target object.
static PVOID LookupElementNameInDirectory(POBJECT_DIRECTORY dir, const OBJECT_STRING *element, bool follow) {
    if (dir == DosDevicesDirectoryObject && follow) {
        int letter = DriveLetterIndex(element);
        if (letter >= 0 && DosDevicesDriveLetterMap[letter])
            return DosDevicesDriveLetterMap[letter];
    }
    ULONG steps = 0;
    for (POBJECT_HEADER_NAME_INFO n = dir->HashBuckets[ComputeHashIndex(element)]; n; n = n->ChainLink) {
        if (++steps == 10000) {
            XK_SERIAL("*** ob: hash chain loops in directory %p (looking up '%.*s')\n", dir, (int)element->Length, element->Buffer);
            return nullptr;
        }
        if (n->Name.Length != element->Length || strncasecmp(n->Name.Buffer, element->Buffer, element->Length) != 0)
            continue;
        PVOID o = (POBJECT_HEADER)(n + 1) + 1;
        if (follow && OBJECT_TO_OBJECT_HEADER(o)->Type == &ObSymbolicLinkObjectType)
            o = ((POBJECT_SYMBOLIC_LINK)o)->LinkTargetObject;
        return o;
    }
    return nullptr;
}

// Split off the first path element of `rest` (no leading '\'); `rest` becomes what follows the '\'.
static void SplitElement(OBJECT_STRING *rest, OBJECT_STRING *element) {
    USHORT i = 0;
    while (i < rest->Length && rest->Buffer[i] != '\\')
        i++;
    element->Buffer = rest->Buffer;
    element->Length = element->MaximumLength = i;
    if (i < rest->Length)
        i++; // skip the separator
    rest->Buffer += i;
    rest->Length -= i;
    rest->MaximumLength = rest->Length;
}

// Resolve the starting directory/object for a name (Root handle rules, spec/stock/10 §3). Referenced on success.
static NTSTATUS ResolveRoot(HANDLE RootDirectory, OBJECT_STRING *rest, PVOID *start) {
    if (!RootDirectory) {
        if (!rest->Length || rest->Buffer[0] != '\\')
            return STATUS_OBJECT_NAME_INVALID;
        rest->Buffer++;
        rest->Length--;
        *start = RootDirectoryObject;
    } else {
        if (rest->Length && rest->Buffer[0] == '\\')
            return STATUS_OBJECT_NAME_INVALID;
        if (RootDirectory == ObDosDevicesDirectory())
            *start = DosDevicesDirectoryObject;
        else if (RootDirectory == ObWin32NamedObjectsDirectory())
            *start = Win32NamedObjectsDirectoryObject;
        else if (!(*start = LookupHandle(RootDirectory)))
            return STATUS_INVALID_HANDLE;
    }
    ObfReferenceObject(*start);
    return STATUS_SUCCESS;
}

static NTSTATUS LookupObjectNameEx(HANDLE RootDirectory, POBJECT_STRING ObjectName, ULONG Attributes, POBJECT_TYPE ObjectType, PVOID ParseContext,
                                   PVOID *Object, ULONG Depth, bool StopAtParse, OBJECT_STRING *Remaining);

static NTSTATUS LookupObjectName(HANDLE RootDirectory, POBJECT_STRING ObjectName, ULONG Attributes, POBJECT_TYPE ObjectType, PVOID ParseContext,
                                 PVOID *Object) {
    return LookupObjectNameEx(RootDirectory, ObjectName, Attributes, ObjectType, ParseContext, Object, 0, false, nullptr);
}

// Follow a path link: look up LinkTarget + "\" + rest from the root. `separator`: the link's name was followed by a '\' even if nothing comes after it ("C:\"
// -> "<target>\", the root directory, not the volume itself). A target that already ends in '\' gets no second one: the reference opens the rest relative to
// the target folder (spec/stock/26 §5), so "S:\name" through "...\Extras\" is "...\Extras\name", not "...\Extras\\name" (a doubled separator the file system
// accepts only while the folders before it are open, spec/stock/04b).
static NTSTATUS Reparse(POBJECT_SYMBOLIC_LINK link, const OBJECT_STRING *rest, bool separator, ULONG Attributes, POBJECT_TYPE ObjectType, PVOID ParseContext,
                        PVOID *Object, ULONG Depth) {
    if (Depth >= 8)
        return STATUS_OBJECT_PATH_NOT_FOUND;
    separator |= rest->Length != 0;
    ULONG targetLength = link->LinkTarget.Length; // the target without its own trailing '\', which then is the separator
    if (targetLength && link->LinkTarget.Buffer[targetLength - 1] == '\\') {
        targetLength--;
        separator = true;
    }
    ULONG len = targetLength + (separator ? 1 + rest->Length : 0);
    if (len > 0xFFFF)
        return STATUS_OBJECT_NAME_INVALID;
    auto buf = (PCHAR)ExAllocatePoolWithTag(len ? len : 1, 'prbO');
    if (!buf)
        return STATUS_INSUFFICIENT_RESOURCES_OB;
    memcpy(buf, link->LinkTarget.Buffer, targetLength);
    if (separator) {
        buf[targetLength] = '\\';
        memcpy(buf + targetLength + 1, rest->Buffer, rest->Length);
    }
    OBJECT_STRING name = {(USHORT)len, (USHORT)len, buf};
    NTSTATUS status = LookupObjectNameEx(nullptr, &name, Attributes, ObjectType, ParseContext, Object, Depth + 1, false, nullptr);
    ExFreePool(buf);
    return status;
}

static NTSTATUS LookupObjectNameEx(HANDLE RootDirectory, POBJECT_STRING ObjectName, ULONG Attributes, POBJECT_TYPE ObjectType, PVOID ParseContext,
                                   PVOID *Object, ULONG Depth, bool StopAtParse, OBJECT_STRING *Remaining) {
    *Object = nullptr;
    OBJECT_STRING rest = ObjectName ? *ObjectName : OBJECT_STRING{0, 0, nullptr};
    KIRQL old = KeRaiseIrqlToDpcLevel();
    PVOID current;
    NTSTATUS status = ResolveRoot(RootDirectory, &rest, &current);
    if (!NT_SUCCESS(status)) {
        KfLowerIrql(old);
        return status;
    }
    for (;;) {
        POBJECT_TYPE type = OBJECT_TO_OBJECT_HEADER(current)->Type;
        if (type != &ObDirectoryObjectType && type->ParseProcedure && StopAtParse) {
            KfLowerIrql(old);
            *Remaining = rest;
            *Object = current;
            return STATUS_SUCCESS;
        }
        if (type != &ObDirectoryObjectType && type->ParseProcedure) {
            // Hand the rest of the path (with its leading '\') to the object's parse procedure.
            KfLowerIrql(old);
            OBJECT_STRING remaining = rest;
            // Give the parse procedure the separator in front of the rest: "\Device\CdRom0\" opens the root directory ("\"), "\Device\CdRom0" the volume itself
            // ("").
            if (ObjectName && remaining.Buffer > ObjectName->Buffer && remaining.Buffer[-1] == '\\') {
                remaining.Buffer--;
                remaining.Length++;
                remaining.MaximumLength = remaining.Length;
            }
            PVOID result = nullptr;
            status = type->ParseProcedure(current, ObjectType, Attributes, ObjectName, &remaining, ParseContext, &result);
            ObfDereferenceObject(current);
            if (!NT_SUCCESS(status))
                return status;
            if (ObjectType && OBJECT_TO_OBJECT_HEADER(result)->Type != ObjectType) {
                ObfDereferenceObject(result);
                return STATUS_OBJECT_TYPE_MISMATCH;
            }
            *Object = result;
            return STATUS_SUCCESS;
        }
        if (!rest.Length)
            break;
        if (type != &ObDirectoryObjectType) {
            status = STATUS_OBJECT_PATH_NOT_FOUND;
            break;
        }
        OBJECT_STRING element;
        SplitElement(&rest, &element);
        if (!element.Length) {
            status = STATUS_OBJECT_NAME_INVALID;
            break;
        }
        bool follow = rest.Length || ObjectType != &ObSymbolicLinkObjectType;
        PVOID next = LookupElementNameInDirectory((POBJECT_DIRECTORY)current, &element, false);
        if (next && follow && OBJECT_TO_OBJECT_HEADER(next)->Type == &ObSymbolicLinkObjectType) {
            auto link = (POBJECT_SYMBOLIC_LINK)next;
            if (link->PathLink) {
                ObfReferenceObject(link);
                ObfDereferenceObject(current);
                KfLowerIrql(old);
                bool separator = rest.Buffer > element.Buffer + element.Length;
                status = Reparse(link, &rest, separator, Attributes, ObjectType, ParseContext, Object, Depth);
                ObfDereferenceObject(link);
                return status;
            }
            next = link->LinkTargetObject;
        }
        if (!next) {
            status = rest.Length ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
            break;
        }
        ObfReferenceObject(next);
        ObfDereferenceObject(current);
        current = next;
    }
    if (NT_SUCCESS(status) && ObjectType && OBJECT_TO_OBJECT_HEADER(current)->Type != ObjectType)
        status = STATUS_OBJECT_TYPE_MISMATCH;
    KfLowerIrql(old);
    if (!NT_SUCCESS(status)) {
        ObfDereferenceObject(current);
        return status;
    }
    *Object = current;
    return STATUS_SUCCESS;
}

// --- Creation and insertion

XBAPI NTSTATUS NTAPI ObCreateObject(POBJECT_TYPE ObjectType, POBJECT_ATTRIBUTES ObjectAttributes, ULONG ObjectBodySize, PVOID *Object) {
    *Object = nullptr;
    POBJECT_STRING name = ObjectAttributes ? ObjectAttributes->ObjectName : nullptr;
    if (!name || !name->Length) {
        auto h = (POBJECT_HEADER)ObjectType->AllocateProcedure(ObjectBodySize + sizeof(OBJECT_HEADER), ObjectType->PoolTag);
        if (!h)
            return STATUS_INSUFFICIENT_RESOURCES_OB;
        *h = {1, 0, ObjectType, 0};
        *Object = h + 1;
        return STATUS_SUCCESS;
    }
    // The object keeps only the final path element as its name.
    USHORT start = name->Length;
    while (start && name->Buffer[start - 1] != '\\')
        start--;
    USHORT len = name->Length - start;
    if (!len)
        return STATUS_OBJECT_NAME_INVALID;
    ULONG body = (ObjectBodySize + 3) & ~3u;
    auto info = (POBJECT_HEADER_NAME_INFO)ObjectType->AllocateProcedure(sizeof(OBJECT_HEADER_NAME_INFO) + sizeof(OBJECT_HEADER) + body + len,
        ObjectType->PoolTag);
    if (!info)
        return STATUS_INSUFFICIENT_RESOURCES_OB;
    auto h = (POBJECT_HEADER)(info + 1);
    *h = {1, 0, ObjectType, OB_FLAG_NAMED_OBJECT};
    info->ChainLink = nullptr;
    info->Directory = nullptr;
    info->Name.Buffer = (PCHAR)(h + 1) + body;
    info->Name.Length = info->Name.MaximumLength = len;
    memcpy(info->Name.Buffer, name->Buffer + start, len);
    *Object = h + 1;
    return STATUS_SUCCESS;
}

static void InsertIntoDirectory(POBJECT_DIRECTORY dir, PVOID Object) {
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(Object);
    POBJECT_HEADER_NAME_INFO n = OBJECT_HEADER_TO_NAME_INFO(h);
    XK_MARK("mark: ob: into dir, hashing");
    ULONG bucket = ComputeHashIndex(&n->Name);
    XK_MARK("mark: ob: into dir, hashed");
    OB_STEP("ob: into dir %p bucket %lu (head %p): name '%.*s' (length %u at %p)\n", dir, bucket, dir->HashBuckets[bucket],
            (int)(n->Name.Length < 40 ? n->Name.Length : 40), n->Name.Buffer, n->Name.Length, n->Name.Buffer);
    ULONG steps = 0;
    for (POBJECT_HEADER_NAME_INFO e = dir->HashBuckets[bucket]; e; e = e->ChainLink) {
        if (++steps <= 8)
            OB_STEP("ob:   chain %lu: %p -> %p\n", steps, e, e->ChainLink);
        if (steps == 10000) {
            XK_SERIAL("*** ob: hash chain loops in directory %p bucket %lu (inserting %p)\n", dir, bucket, Object);
            break;
        }
        if (e == n) {
            ReportObject("inserted twice into a directory (skipped)", Object, __builtin_return_address(0));
            return;
        }
    }
    OB_STEP("ob: into dir: chain checked (%lu entries)\n", steps);
    n->ChainLink = dir->HashBuckets[bucket];
    dir->HashBuckets[bucket] = n;
    n->Directory = dir;
    h->Flags |= OB_FLAG_ATTACHED_OBJECT;
    if (dir == DosDevicesDirectoryObject) {
        int letter = DriveLetterIndex(&n->Name);
        if (letter >= 0) {
            DosDevicesDriveLetterMap[letter] =
                h->Type != &ObSymbolicLinkObjectType          ? Object
                : ((POBJECT_SYMBOLIC_LINK)Object)->PathLink ? nullptr : ((POBJECT_SYMBOLIC_LINK)Object)->LinkTargetObject;
        }
    }
    OB_STEP("ob: into dir: linked; referencing\n");
    ObfReferenceObject(dir);
    ObfReferenceObject(Object);
    OB_STEP("ob: into dir: done\n");
}

// At DISPATCH_LEVEL; the caller dereferences afterwards (the directory link reference and dir reference).
static void DetachNamedObject(PVOID Object) {
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(Object);
    POBJECT_HEADER_NAME_INFO n = OBJECT_HEADER_TO_NAME_INFO(h);
    POBJECT_DIRECTORY dir = n->Directory;
    POBJECT_HEADER_NAME_INFO *link = &dir->HashBuckets[ComputeHashIndex(&n->Name)];
    while (*link && *link != n)
        link = &(*link)->ChainLink;
    if (*link)
        *link = n->ChainLink;
    if (dir == DosDevicesDirectoryObject) {
        int letter = DriveLetterIndex(&n->Name);
        if (letter >= 0)
            DosDevicesDriveLetterMap[letter] = nullptr;
    }
    n->Directory = nullptr;
    h->Flags &= ~OB_FLAG_ATTACHED_OBJECT;
}

static void DetachAndRelease(PVOID Object) {
    POBJECT_DIRECTORY dir = OBJECT_HEADER_TO_NAME_INFO(OBJECT_TO_OBJECT_HEADER(Object))->Directory;
    DetachNamedObject(Object);
    ObfDereferenceObject(Object);
    ObfDereferenceObject(dir);
}

XBAPI NTSTATUS NTAPI ObInsertObject(PVOID Object, POBJECT_ATTRIBUTES ObjectAttributes, ULONG ObjectPointerBias, PHANDLE Handle) {
    *Handle = nullptr;
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(Object);
    NTSTATUS status = STATUS_SUCCESS;
    PVOID target = Object; // the object the new handle refers to
    KIRQL old = KeRaiseIrqlToDpcLevel();

    if (h->Flags & OB_FLAG_NAMED_OBJECT) {
        OBJECT_STRING rest = *ObjectAttributes->ObjectName;
        PVOID dir = nullptr; // stays null when the root does not resolve (released below only if set)
        status = ResolveRoot(ObjectAttributes->RootDirectory, &rest, &dir);
        OB_STEP("ob: insert root %#lx dir %p\n", status, dir);
        // Walk to the parent directory (all elements but the last).
        while (NT_SUCCESS(status)) {
            OBJECT_STRING element;
            SplitElement(&rest, &element);
            if (!element.Length) {
                status = STATUS_OBJECT_NAME_INVALID;
                break;
            }
            if (OBJECT_TO_OBJECT_HEADER(dir)->Type != &ObDirectoryObjectType) {
                status = STATUS_OBJECT_PATH_NOT_FOUND;
                break;
            }
            OB_STEP("ob: insert element '%.*s' in %p\n", (int)element.Length, element.Buffer, dir);
            PVOID found = LookupElementNameInDirectory((POBJECT_DIRECTORY)dir, &element, rest.Length != 0);
            OB_STEP("ob: insert found %p\n", found);
            if (!rest.Length) { // final element
                if (!found) {
                    InsertIntoDirectory((POBJECT_DIRECTORY)dir, Object);
                } else if ((ObjectAttributes->Attributes & OBJ_OPENIF) && OBJECT_TO_OBJECT_HEADER(found)->Type == h->Type) {
                    target = found;
                    status = STATUS_OBJECT_NAME_EXISTS;
                } else {
                    status = STATUS_OBJECT_NAME_COLLISION;
                }
                break;
            }
            if (!found || OBJECT_TO_OBJECT_HEADER(found)->Type != &ObDirectoryObjectType) {
                status = STATUS_OBJECT_PATH_NOT_FOUND;
                break;
            }
            ObfReferenceObject(found);
            ObfDereferenceObject(dir);
            dir = found;
        }
        if (dir)
            ObfDereferenceObject(dir);
    }
    OB_STEP("ob: insert status %#lx; creating handle\n", status);
    if (NT_SUCCESS(status)) {
        HANDLE handle = CreateObjectHandle(target);
        OB_STEP("ob: insert handle %p\n", handle);
        if (!handle) {
            if (target == Object && (h->Flags & OB_FLAG_ATTACHED_OBJECT))
                DetachAndRelease(Object);
            status = STATUS_INSUFFICIENT_RESOURCES_OB;
        } else {
            OBJECT_TO_OBJECT_HEADER(target)->PointerCount += ObjectPointerBias + 1;
            if (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_PERMANENT))
                h->Flags |= OB_FLAG_PERMANENT_OBJECT;
            *Handle = handle;
        }
    }
    OB_STEP("ob: insert lowering IRQL to %u\n", old);
    KfLowerIrql(old);
    OB_STEP("ob: insert dereferencing\n");
    ObfDereferenceObject(Object); // the creator's reference
    return status;
}

XBAPI NTSTATUS NTAPI ObOpenObjectByName(POBJECT_ATTRIBUTES ObjectAttributes, POBJECT_TYPE ObjectType, PVOID ParseContext, PHANDLE Handle) {
    *Handle = nullptr;
    PVOID o;
    NTSTATUS status = LookupObjectName(ObjectAttributes->RootDirectory, ObjectAttributes->ObjectName, ObjectAttributes->Attributes, ObjectType, ParseContext,
                                       &o);
    if (!NT_SUCCESS(status))
        return status;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    HANDLE h = CreateObjectHandle(o);
    KfLowerIrql(old);
    if (!h) {
        ObfDereferenceObject(o);
        return STATUS_INSUFFICIENT_RESOURCES_OB;
    }
    *Handle = h;
    return STATUS_SUCCESS;
}

XBAPI NTSTATUS NTAPI ObOpenObjectByPointer(PVOID Object, POBJECT_TYPE ObjectType, PHANDLE Handle) {
    *Handle = nullptr;
    NTSTATUS status = ObReferenceObjectByPointer(Object, ObjectType);
    if (!NT_SUCCESS(status))
        return status;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    HANDLE h = CreateObjectHandle(Object);
    KfLowerIrql(old);
    if (!h) {
        ObfDereferenceObject(Object);
        return STATUS_INSUFFICIENT_RESOURCES_OB;
    }
    *Handle = h;
    return STATUS_SUCCESS;
}

XBAPI NTSTATUS NTAPI ObReferenceObjectByName(POBJECT_STRING ObjectName, ULONG Attributes, POBJECT_TYPE ObjectType, PVOID ParseContext, PVOID *Object) {
    return LookupObjectName(nullptr, ObjectName, Attributes, ObjectType, ParseContext, Object);
}

XBAPI NTSTATUS NTAPI NtClose(HANDLE Handle) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    PVOID o = RemoveHandle(Handle);
    if (!o) {
        KfLowerIrql(old);
        return STATUS_INVALID_HANDLE;
    }
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(o);
    LONG handles = h->HandleCount--;
    if (h->Type->CloseProcedure) {
        KfLowerIrql(old);
        h->Type->CloseProcedure(o, handles);
        old = KeRaiseIrqlToDpcLevel();
    }
    if (h->HandleCount == 0 && (h->Flags & OB_FLAG_ATTACHED_OBJECT) && !(h->Flags & OB_FLAG_PERMANENT_OBJECT))
        DetachAndRelease(o);
    KfLowerIrql(old);
    ObfDereferenceObject(o);
    return STATUS_SUCCESS;
}

XBAPI void NTAPI ObMakeTemporaryObject(PVOID Object) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(Object);
    h->Flags &= ~OB_FLAG_PERMANENT_OBJECT;
    if (h->HandleCount == 0 && (h->Flags & OB_FLAG_ATTACHED_OBJECT))
        DetachAndRelease(Object);
    KfLowerIrql(old);
}

XBAPI NTSTATUS NTAPI NtDuplicateObject(HANDLE SourceHandle, PHANDLE TargetHandle, ULONG Options) {
    constexpr ULONG DUPLICATE_CLOSE_SOURCE = 1;
    PVOID o;
    NTSTATUS status = ObReferenceObjectByHandle(SourceHandle, nullptr, &o);
    if (!NT_SUCCESS(status)) {
        *TargetHandle = nullptr;
        return status;
    }
    KIRQL old = KeRaiseIrqlToDpcLevel();
    HANDLE h = CreateObjectHandle(o);
    KfLowerIrql(old);
    if (!h) {
        ObfDereferenceObject(o);
        *TargetHandle = nullptr;
        return STATUS_INSUFFICIENT_RESOURCES_OB;
    }
    *TargetHandle = h;
    if (Options & DUPLICATE_CLOSE_SOURCE)
        NtClose(SourceHandle);
    return STATUS_SUCCESS;
}

// --- Directory and symbolic link objects

XBAPI NTSTATUS NTAPI NtCreateDirectoryObject(PHANDLE DirectoryHandle, POBJECT_ATTRIBUTES ObjectAttributes) {
    PVOID dir = nullptr;
    NTSTATUS status = ObCreateObject(&ObDirectoryObjectType, ObjectAttributes, sizeof(OBJECT_DIRECTORY), &dir);
    if (!NT_SUCCESS(status)) {
        *DirectoryHandle = nullptr;
        return status;
    }
    memset(dir, 0, sizeof(OBJECT_DIRECTORY));
    return ObInsertObject(dir, ObjectAttributes, 0, DirectoryHandle);
}

XBAPI NTSTATUS NTAPI NtOpenDirectoryObject(PHANDLE DirectoryHandle, POBJECT_ATTRIBUTES ObjectAttributes) {
    return ObOpenObjectByName(ObjectAttributes, &ObDirectoryObjectType, nullptr, DirectoryHandle);
}

// One entry per call, numbered over the hash buckets in order; *Context is the index of the next one (spec/stock/30 §2-§5). A name that does not fit is
// cut to the buffer and still moves *Context on, with STATUS_BUFFER_TOO_SMALL and the length it needs; the name gets no terminating zero.
XBAPI NTSTATUS NTAPI NtQueryDirectoryObject(HANDLE DirectoryHandle, PVOID Buffer, ULONG Length, BOOLEAN RestartScan, PULONG Context, PULONG ReturnLength) {
    if (Length < sizeof(OBJECT_DIRECTORY_INFORMATION))
        return STATUS_INVALID_PARAMETER;
    POBJECT_DIRECTORY dir;
    NTSTATUS status = ObReferenceObjectByHandle(DirectoryHandle, &ObDirectoryObjectType, (PVOID *)&dir);
    if (!NT_SUCCESS(status))
        return status;
    ULONG wanted = RestartScan ? 0 : *Context;  // the index of the entry to return
    ULONG index = 0;                            // the index of the entry the walk is at
    ULONG reported = 0;                         // what goes into *ReturnLength: the length the entry needs, 0 when there is none
    status = STATUS_NO_MORE_ENTRIES;
    POBJECT_HEADER_NAME_INFO found = nullptr;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    for (ULONG b = 0; b < OB_NUMBER_HASH_BUCKETS && !found; b++) {
        for (POBJECT_HEADER_NAME_INFO n = dir->HashBuckets[b]; n && !found; n = n->ChainLink) {
            if (index++ == wanted)
                found = n;
        }
    }
    if (found) {
        reported = sizeof(OBJECT_DIRECTORY_INFORMATION) + found->Name.Length;
        ULONG copied = found->Name.Length;
        status = STATUS_SUCCESS;
        if (Length < reported) {
            copied = Length - sizeof(OBJECT_DIRECTORY_INFORMATION);
            status = STATUS_BUFFER_TOO_SMALL;
        }
        auto info = (POBJECT_DIRECTORY_INFORMATION)Buffer;
        info->Name.Length = found->Name.Length;
        info->Name.MaximumLength = found->Name.Length;
        info->Name.Buffer = (PCHAR)(info + 1);
        info->Type = ((POBJECT_HEADER)(found + 1))->Type->PoolTag;
        memcpy(info->Name.Buffer, found->Name.Buffer, copied);
        *Context = wanted + 1;
    }
    KfLowerIrql(old);
    ObfDereferenceObject(dir);
    if (ReturnLength)
        *ReturnLength = reported;
    return status;
}

static void NTAPI DeleteSymbolicLink(PVOID Object) {
    auto link = (POBJECT_SYMBOLIC_LINK)Object;
    if (link->LinkTargetObject)
        ObfDereferenceObject(link->LinkTargetObject);
    if (link->LinkTarget.Buffer)
        ExFreePool(link->LinkTarget.Buffer);
}

// Whether a link target goes past a device into a path, from where the lookup stopped (spec/stock/26 §3, §3.1): after a device, anything left is a path;
// after another object with a parse procedure (\Device\Harddisk0), its first element still names the device ("Partition1"), and only what follows it (a
// trailing '\' included) is a path.
static bool IsPathPastDevice(PVOID Stopped, const OBJECT_STRING &Remaining) {
    if (!Remaining.Length)
        return false;
    if (OBJECT_TO_OBJECT_HEADER(Stopped)->Type == &IoDeviceObjectType)
        return true;
    ULONG i = Remaining.Buffer[0] == '\\' ? 1 : 0;
    while (i < Remaining.Length && Remaining.Buffer[i] != '\\')
        i++;
    return i < Remaining.Length;
}

// Whether the part of a link target the object manager walked (everything before Remaining) has a doubled separator (spec/stock/26 §3 step 2.2).
static bool HasDoubledSeparator(POBJECT_STRING Target, const OBJECT_STRING &Remaining) {
    ULONG walked = Target->Length - Remaining.Length;
    for (ULONG i = 1; i < walked; i++) {
        if (Target->Buffer[i] == '\\' && Target->Buffer[i - 1] == '\\')
            return true;
    }
    return false;
}

// Permanent link LinkName -> object named TargetName (which must already exist).
NTSTATUS CreateSymbolicLink(POBJECT_STRING LinkName, POBJECT_STRING TargetName, bool OpenPathTarget) {
    bool trace = TraceSymbolicLink;
    // Resolve up to the first object with a parse procedure: a target like
    // "\Device\Harddisk0\Partition1\Games\X" makes a path link into that device.
    PVOID target;
    OBJECT_STRING remaining = {};
    NTSTATUS status = LookupObjectNameEx(nullptr, TargetName, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &target, 0, true, &remaining);
    if (trace)
        XK_SERIAL("ob: link target lookup %#lx -> %p\n", status, target);
    // A title's link whose target is malformed or names nothing before a device or a parse procedure is an invalid parameter (spec/stock/26 §3 steps 1-3:
    // not starting with '\', a doubled separator, a missing name, a path past an object without a parse procedure).
    if (OpenPathTarget && NT_SUCCESS(status) && HasDoubledSeparator(TargetName, remaining)) {
        ObfDereferenceObject(target);
        status = STATUS_INVALID_PARAMETER;
    }
    if (!NT_SUCCESS(status))
        return OpenPathTarget ? STATUS_INVALID_PARAMETER : status;
    // A partition named exactly (\Device\Harddisk0\PartitionN, no path after it) must exist: 0xC0000034 for an unknown one (spec/stock/26 §3.1, §4).
    if (OpenPathTarget && remaining.Length != 0 && OBJECT_TO_OBJECT_HEADER(target)->Type != &IoDeviceObjectType && !IsPathPastDevice(target, remaining)) {
        PVOID device;
        status = ObReferenceObjectByName(TargetName, OBJ_CASE_INSENSITIVE, &IoDeviceObjectType, nullptr, &device);
        if (!NT_SUCCESS(status)) {
            ObfDereferenceObject(target);
            return status;
        }
        ObfDereferenceObject(device);
    }
    // A path inside a device, for a title's link: open the whole target as a folder first, before the link exists (spec/stock/26 §3 step 5: no access,
    // share read | write | delete, FILE_DIRECTORY_FILE). A missing folder fails the link with the open's status: 0xC000003A for a missing parent,
    // 0xC0000034 for the last folder, 0xC0000103 for a file (spec/stock/26 §4).
    if (OpenPathTarget && IsPathPastDevice(target, remaining)) {
        OBJECT_ATTRIBUTES targetAttrs = {nullptr, TargetName, OBJ_CASE_INSENSITIVE};
        IO_STATUS_BLOCK iosb;
        HANDLE folder;
        status = NtOpenFile(&folder, 0, &targetAttrs, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_DIRECTORY_FILE);
        if (trace)
            XK_SERIAL("ob: link target folder open %#lx\n", status);
        if (!NT_SUCCESS(status)) {
            ObfDereferenceObject(target);
            return status;
        }
        NtClose(folder);
    }
    OBJECT_ATTRIBUTES attrs = {nullptr, LinkName, OBJ_PERMANENT | OBJ_CASE_INSENSITIVE};
    POBJECT_SYMBOLIC_LINK link;
    status = ObCreateObject(&ObSymbolicLinkObjectType, &attrs, sizeof(OBJECT_SYMBOLIC_LINK), (PVOID *)&link);
    if (trace)
        XK_SERIAL("ob: link object %#lx -> %p\n", status, link);
    if (!NT_SUCCESS(status)) {
        ObfDereferenceObject(target);
        return status;
    }
    link->LinkTargetObject = target;
    link->PathLink = remaining.Length != 0;
    link->LinkTarget.Buffer = (PCHAR)ExAllocatePoolWithTag(TargetName->Length + 1, 'bmyS');
    if (!link->LinkTarget.Buffer) {
        ObfDereferenceObject(link);
        return STATUS_INSUFFICIENT_RESOURCES_OB;
    }
    memcpy(link->LinkTarget.Buffer, TargetName->Buffer, TargetName->Length);
    link->LinkTarget.Buffer[TargetName->Length] = 0;
    link->LinkTarget.Length = TargetName->Length;
    link->LinkTarget.MaximumLength = (USHORT)(TargetName->Length + 1);
    HANDLE h;
    if (trace)
        XK_SERIAL("ob: link target buffer %p; inserting\n", link->LinkTarget.Buffer);
    status = ObInsertObject(link, &attrs, 0, &h);
    if (trace)
        XK_SERIAL("ob: link inserted %#lx, handle %p\n", status, h);
    if (NT_SUCCESS(status))
        NtClose(h);
    if (trace)
        XK_SERIAL("ob: link handle closed\n");
    return status;
}

XBAPI NTSTATUS NTAPI NtOpenSymbolicLinkObject(PHANDLE LinkHandle, POBJECT_ATTRIBUTES ObjectAttributes) {
    return ObOpenObjectByName(ObjectAttributes, &ObSymbolicLinkObjectType, nullptr, LinkHandle);
}

XBAPI NTSTATUS NTAPI NtQuerySymbolicLinkObject(HANDLE LinkHandle, POBJECT_STRING LinkTarget, PULONG ReturnedLength) {
    POBJECT_SYMBOLIC_LINK link;
    NTSTATUS status = ObReferenceObjectByHandle(LinkHandle, &ObSymbolicLinkObjectType, (PVOID *)&link);
    if (!NT_SUCCESS(status))
        return status;
    USHORT len = link->LinkTarget.Length;
    if (ReturnedLength)
        *ReturnedLength = len;
    if (len > LinkTarget->MaximumLength) {
        status = STATUS_BUFFER_TOO_SMALL;
    } else {
        memcpy(LinkTarget->Buffer, link->LinkTarget.Buffer, len);
        LinkTarget->Length = len;
        if (len < LinkTarget->MaximumLength)
            LinkTarget->Buffer[len] = 0;
    }
    ObfDereferenceObject(link);
    return status;
}

// --- Initialisation (spec/stock/02 §2.4): root, \??, \Device, \Win32NamedObjects.

POBJECT_DIRECTORY CreateDirectory(const char *Path) {
    OBJECT_STRING name = ObjectName(Path);
    OBJECT_ATTRIBUTES attrs = {nullptr, &name, OBJ_PERMANENT | OBJ_CASE_INSENSITIVE};
    HANDLE h;
    if (!NT_SUCCESS(NtCreateDirectoryObject(&h, &attrs)))
        return nullptr;
    POBJECT_DIRECTORY dir;
    ObReferenceObjectByHandle(h, &ObDirectoryObjectType, (PVOID *)&dir);
    NtClose(h);
    ObfDereferenceObject(dir); // kept alive by its directory link (permanent)
    return dir;
}

void InitObjectManager() {
    KeInitializeEvent(&DefaultWaitObject, NotificationEvent, TRUE);
    ObpObjectHandleTable.HandleCount = 0;
    ObpObjectHandleTable.FirstFreeTableEntry = -1;
    ObpObjectHandleTable.NextHandleNeedingPool = nullptr;
    ObpObjectHandleTable.RootTable = ObpObjectHandleTable.BuiltinRootTable;

    PVOID root;
    if (!NT_SUCCESS(ObCreateObject(&ObDirectoryObjectType, nullptr, sizeof(OBJECT_DIRECTORY), &root)))
        KeBugCheck(0x5E);
    memset(root, 0, sizeof(OBJECT_DIRECTORY));
    RootDirectoryObject = (POBJECT_DIRECTORY)root; // holds its creation reference forever
    DosDevicesDirectoryObject = CreateDirectory("\\??");
    POBJECT_DIRECTORY devices = CreateDirectory("\\Device");
    Win32NamedObjectsDirectoryObject = CreateDirectory("\\Win32NamedObjects");
    if (!DosDevicesDirectoryObject || !devices || !Win32NamedObjectsDirectoryObject)
        KeBugCheck(0x5E); // OBJECT_INITIALIZATION_FAILED
}

} // namespace xk::objects
