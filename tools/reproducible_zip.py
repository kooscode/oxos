#!/usr/bin/env python3
"""Packs a zip that depends only on its files' names and contents: the same input gives the same bytes on every build.

usage: reproducible_zip.py OUT.zip PATH ...        (in the folder the paths are relative to, as `zip -r OUT.zip PATH ...`)

Entries are sorted by name (a folder before what it holds), stored with deflate level 9, and carry no owner; a file is 0644, or 0755 when its owner may
run it, a folder 0755. With SOURCE_DATE_EPOCH set (seconds since 1970, reproducible-builds.org; `make release VERSION=...` sets it to the commit's time)
every entry has that time, in UTC; without it each keeps its file's own time. The other release tools pack with add_file and add_data.
"""
import os, sys, time, zipfile

ZIP_FIRST_YEAR = 1980  # the earliest year a zip entry's time can hold


def entry_time(path=None):
    """An entry's time: SOURCE_DATE_EPOCH when set, else path's modification time (now, without a path), as zipfile's (year, month, day, h, m, s)."""
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch is not None:
        if not epoch.isdigit():
            sys.exit(f"SOURCE_DATE_EPOCH={epoch} is not a number of seconds")
        stamp = time.gmtime(int(epoch))
    else:
        stamp = time.localtime(os.path.getmtime(path) if path else None)
    if stamp.tm_year < ZIP_FIRST_YEAR:
        return (ZIP_FIRST_YEAR, 1, 1, 0, 0, 0)
    return stamp[:6]


def add_data(archive, name, data, mode=0o644, path=None):
    """Adds data as the entry name; path is the file whose time it takes without SOURCE_DATE_EPOCH."""
    info = zipfile.ZipInfo(name, entry_time(path))
    info.create_system = 3  # Unix: the mode below is read
    info.external_attr = (mode | (0o040000 if name.endswith("/") else 0o100000)) << 16 | (0x10 if name.endswith("/") else 0)
    info.compress_type = zipfile.ZIP_STORED if name.endswith("/") else zipfile.ZIP_DEFLATED
    archive.writestr(info, data, compresslevel=9)


def add_file(archive, path, name):
    """Adds the file at path as the entry name."""
    with open(path, "rb") as file:
        add_data(archive, name, file.read(), 0o755 if os.stat(path).st_mode & 0o100 else 0o644, path)


def list_tree(paths):
    """The files and folders under paths, each once, sorted by entry name (folders end in /)."""
    names = set()
    for path in paths:
        path = path.rstrip("/")
        if not os.path.isdir(path):
            names.add(path)
            continue
        names.add(path + "/")
        for folder, folders, files in os.walk(path):
            names.update(os.path.join(folder, name) + "/" for name in folders)
            names.update(os.path.join(folder, name) for name in files)
    return sorted(names)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    out, paths = sys.argv[1], sys.argv[2:]
    with zipfile.ZipFile(out + ".part", "w") as archive:
        for name in list_tree(paths):
            if name.endswith("/"):
                add_data(archive, name, b"", 0o755, name)
            else:
                add_file(archive, name, name)
    os.replace(out + ".part", out)


if __name__ == "__main__":
    main()
