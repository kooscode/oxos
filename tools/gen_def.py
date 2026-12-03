#!/usr/bin/env python3
"""Generate the kernel's NONAME ordinal .def file from the export table (kernel/exports.txt).

usage: gen_def.py EXPORTS_TXT OUT_DEF [--nm LLVM_NM OBJECT...]

The table has one row per ordinal: ordinal, name, calling convention, argument bytes, kind, and for an export whose name is not the kernel's own symbol, the
kernel function it is (kernel_symbol). The columns are lined up with spaces, so the file reads as a table; "-" marks an empty field (the argument bytes of a
cdecl function), and an empty kernel_symbol is left out. That function is written as its C++ name, `xk::io::OpenFile` (the SDK's oxos_file_open): the kernel's objects, read
with llvm-nm, give the one symbol that defines it (?OpenFile@io@xk@@...); none, or more than one (an overload), stops the build. A name without `::` is used
as it is (a C symbol).
Calling conventions: stdcall, fastcall, cdecl, and compiler: a 64-bit arithmetic helper the compiler calls itself (_alldiv, ...), with its own register
convention. OXOS exports these and its C library to kernel extensions at its own ordinals 367-399 (spec/oxos_internal/34 §9.1).

Kinds:
  func   a function, exported at its ordinal;
  data   a variable, exported at its ordinal with the DATA keyword;
  debug  a debugger-only export (DbgLoadImageSymbols, DbgUnLoadImageSymbols) that the retail kernel leaves out;
         kept in the table for a future debug build, not exported.
"""
import subprocess
import sys

KINDS = ("func", "data", "debug")


def qualified_name(symbol):
    """The C++ name an MSVC-mangled symbol defines ("?OpenFile@io@xk@@YAJ..." -> "xk::io::OpenFile"), or None for anything else (C names, templates,
    constructors and other special names)."""
    if not symbol.startswith("?") or symbol.startswith("??"):
        return None
    parts = []
    for part in symbol[1:].split("@"):
        if not part:
            return "::".join(reversed(parts)) if parts else None
        if not (part[0].isalpha() or part[0] == "_"):
            return None  # a template (?$), an anonymous namespace (?A0x...) or a back reference
        parts.append(part)
    return None


def kernel_symbols(nm, objects):
    """C++ name -> the symbols the kernel's objects define for it."""
    out = subprocess.run([nm, "--defined-only", "--extern-only", "--just-symbol-name", *objects], capture_output=True, text=True, timeout=120)
    if out.returncode:
        sys.exit(f"gen_def.py: {nm} failed: {out.stderr.strip()}")
    names = {}
    for line in out.stdout.splitlines():
        name = qualified_name(line.strip())
        if name:
            names.setdefault(name, set()).add(line.strip())
    return names


def main():
    args = sys.argv[1:]
    if len(args) < 2 or (len(args) > 2 and (args[2] != "--nm" or len(args) < 5)):
        sys.exit(__doc__.split("\n\n")[1])
    table, out = args[:2]
    nm, objects = (args[3], args[4:]) if len(args) > 2 else (None, [])
    cpp = None  # C++ name -> symbols, read when the table first names a kernel function
    lines = ["LIBRARY oxoskrnl.exe", "EXPORTS"]
    count = 0
    for n, line in enumerate(open(table).read().splitlines()[1:], 2):
        fields = line.split()
        if not fields:
            continue
        if len(fields) < 5:
            sys.exit(f"{table}:{n}: {len(fields)} columns, not 5 or 6 (ordinal, name, convention, argument bytes or -, kind, [kernel function])")
        ordinal, name, _conv, _args, kind = fields[:5]
        symbol = fields[5] if len(fields) > 5 else name
        if kind not in KINDS:
            sys.exit(f"{table}:{n}: unknown kind {kind!r} (one of {', '.join(KINDS)})")
        if kind == "debug":
            continue
        if "::" in symbol:
            if not nm:
                sys.exit(f"{table}:{n}: {symbol} is a kernel function: give --nm and the kernel's objects")
            if cpp is None:
                cpp = kernel_symbols(nm, objects)
            found = sorted(cpp.get(symbol, ()))
            if len(found) != 1:
                sys.exit(f"{table}:{n}: {symbol}: " + (f"{len(found)} kernel functions of that name (an overload): {', '.join(found)}" if found
                                                       else "no kernel function of that name"))
            symbol = found[0]
        lines.append(f"    {symbol:<40} @{int(ordinal)} NONAME{' DATA' if kind == 'data' else ''}")
        count += 1
    open(out, "w").write("\n".join(lines) + "\n")
    print(f"{out}: {count} exports")


if __name__ == "__main__":
    main()
