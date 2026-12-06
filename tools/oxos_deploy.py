#!/usr/bin/env python3
"""Send a title's files to a console and start it under the network debugger (VS Code's F5; spec/oxos_internal/52 §7).

usage: oxos_deploy.py HOST DIR [--name NAME] [--no-wait]

HOST is the console's debug name (NAME.local) or debug IP: oxos_gdb.xos with transport = network (C:\\OXOS\\extensions\\oxos_gdb.ini). DIR is the folder to
send (an XODK title's xbox/ folder, data files included); it goes to E:\\oxos_dev\\NAME\\ (NAME: DIR's folder name, or its parent's for xbox/ and bin/),
replacing what was there.
  1. the console's FTP server, XODK Dash (C:\\OXOS\\apps\\xodk_dash.xbe), is found by its discovery answer (UDP 2161); when it is not running, the
     debugger starts it (gdb's `monitor launch`), with `monitor title NAME` and `monitor wait on` so the title then waits for gdb at its start
     (--no-wait: it does not);
  2. DIR is uploaded over FTP and NAME\\default.xbe started (SITE LAUNCH);
  3. the script returns once the debugger answers again, so gdb attaches straight after (`target extended-remote HOST:2159`); with --no-wait it returns
     after the launch (a title that runs on its own, also on a console without oxos_gdb).
The app's symbols for gdb: .oxos/main.elf in the app's build folder (an XODK debug build's bin/main.elf, or main.exe converted).
Python's standard library only.
"""
import argparse
import ftplib
import io
import os
import shutil
import socket
import subprocess
import sys
import time

GDB_PORT = 2159
DISCOVERY_PORT = 2161
FTP_START_TIMEOUT = 60   # seconds for the FTP server to answer after the debugger starts it
DEBUGGER_TIMEOUT = 60    # seconds for the debugger to answer again after the title starts


def discover(timeout):
    """The FTP servers that answer on the local network: {MAC: IP}."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.settimeout(0.3)
    found, end = {}, time.time() + timeout
    while time.time() < end:
        s.sendto(b"OXOS?", ("255.255.255.255", DISCOVERY_PORT))
        try:
            while True:
                data, (ip, _) = s.recvfrom(256)
                parts = data.decode("ascii", "replace").split()
                if len(parts) == 3 and parts[0] == "oxos_ftp":
                    found[parts[1].lower()] = parts[2]
        except socket.timeout:
            pass
        if found:
            return found
    return found


def mac_of(ip):
    """The MAC address the PC's ARP cache has for ip (after talking to it), or None."""
    try:
        for line in open("/proc/net/arp"):
            fields = line.split()
            if fields and fields[0] == ip:
                return fields[3].lower()
    except OSError:
        pass
    try:
        out = subprocess.run(["arp", "-a" if os.name == "nt" else "-n", ip], capture_output=True, text=True, timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    for word in out.replace("-", ":").split():
        if word.count(":") == 5:
            return ":".join(b.zfill(2) for b in word.lower().split(":"))
    return None


def same_console(debug_mac, mac):
    """The FTP server's MAC is the console's own: the debugger's with bit 0 of the last byte cleared (or the same)."""
    if not debug_mac:
        return True
    a, b = debug_mac.split(":"), mac.split(":")
    return a[:5] == b[:5] and int(a[5], 16) & ~1 == int(b[5], 16) & ~1


class Debugger:
    """gdb's remote protocol, enough for monitor commands and a detach."""

    def __init__(self, host):
        self.sock = socket.create_connection((host, GDB_PORT), timeout=10)
        self.ip = self.sock.getpeername()[0]
        self.data = b""

    def packet(self, body):
        self.sock.sendall(b"$" + body + b"#%02x" % (sum(body) & 0xFF))
        while True:  # the reply: skip acks and console output (O packets), acknowledge each packet
            while True:
                start = self.data.find(b"$")
                end = self.data.find(b"#", start)
                if start >= 0 and end >= 0 and len(self.data) >= end + 3:
                    break
                chunk = self.sock.recv(4096)
                if not chunk:
                    raise ConnectionError("the debugger closed the connection")
                self.data += chunk
            reply, self.data = self.data[start + 1:end], self.data[end + 3:]
            self.sock.sendall(b"+")
            if reply.startswith(b"T") or reply.startswith(b"S"):  # the stop our first packet caused (the target was running)
                continue
            if reply.startswith(b"O") and reply != b"OK":
                continue
            return reply

    def monitor(self, command):
        return self.packet(b"qRcmd," + command.encode().hex().encode())

    def detach(self):
        try:
            self.packet(b"D")
        finally:
            self.sock.close()


def ftp_remove(ftp, path):
    """A folder and everything in it (nothing when it does not exist)."""
    try:
        entries = []
        ftp.retrlines("LIST " + path, entries.append)
    except ftplib.error_perm:
        return
    for entry in entries:
        name = entry.split(None, 8)[-1]
        if name in (".", ".."):
            continue
        child = path + "/" + name
        if entry.startswith("d"):
            ftp_remove(ftp, child)
        else:
            ftp.delete(child)
    ftp.rmd(path)


def app_folder(folder):
    """The app's build folder for the sent folder: the parent of an XODK title's xbox/ (or an nxdk app's bin/)."""
    folder = os.path.abspath(folder)
    return os.path.dirname(folder) if os.path.basename(folder).lower() in ("xbox", "bin") else folder


def title_name(folder):
    """The title's folder name on the console: its app's folder name (the one above an XODK debug build's debug/)."""
    app = app_folder(folder)
    return os.path.basename(os.path.dirname(app)) if os.path.basename(app).lower() == "debug" else os.path.basename(app)


def write_symbols(folder):
    """The app's symbols as APP/.oxos/main.elf, the file the VS Code configurations give gdb: an XODK debug build's bin/main.elf as it is, else its
    bin/main.exe (an nxdk app's main.exe beside bin/) converted."""
    app = app_folder(folder)
    os.makedirs(os.path.join(app, ".oxos"), exist_ok=True)
    out = os.path.join(app, ".oxos", "main.elf")
    elf = os.path.join(app, "bin", "main.elf")
    if os.path.isfile(elf):
        shutil.copyfile(elf, out)
        return
    exe = next((e for e in (os.path.join(app, "bin", "main.exe"), os.path.join(app, "main.exe")) if os.path.isfile(e)), None)
    if not exe:
        print(f"warning: no main.elf or main.exe in {app}: no source-level symbols for the app")
        return
    if subprocess.run(["objcopy", "-O", "elf32-i386", exe, out]).returncode:
        sys.exit(f"converting {exe} for gdb failed")


def wait_for_port(host, port, timeout):
    end = time.time() + timeout
    while time.time() < end:
        try:
            socket.create_connection((host, port), timeout=2).close()
            return True
        except OSError:
            time.sleep(1)
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("host", help="the console's debug name (NAME.local) or debug IP")
    ap.add_argument("dir", help="the folder to send (an XODK title's xbox/)")
    ap.add_argument("--name", help="its folder in E:\\oxos_dev\\ (default: from DIR)")
    ap.add_argument("--no-wait", action="store_true", help="the title does not wait for gdb at its start, and the script not for the debugger")
    a = ap.parse_args()
    name = a.name or title_name(a.dir)
    if not os.path.isfile(os.path.join(a.dir, "default.xbe")):
        sys.exit(f"{a.dir} has no default.xbe")
    write_symbols(a.dir)

    debug_ip = debug_mac = None
    try:
        debug_ip = socket.gethostbyname(a.host)
    except OSError:
        pass
    servers = discover(1.0)
    ftp_ip = next((ip for mac, ip in servers.items() if same_console(mac_of(debug_ip) if debug_ip else None, mac)), None) if servers else None
    if not ftp_ip:
        debugger = Debugger(a.host)
        debug_mac = mac_of(debugger.ip)
        debugger.monitor(f"title {name}")
        debugger.monitor("wait off" if a.no_wait else "wait on")
        answer = debugger.monitor("launch C:\\OXOS\\apps\\xodk_dash.xbe")
        debugger.detach()  # the target runs: the debugger starts the FTP server
        print(f"debugger {debugger.ip}: starting the FTP server ({answer.decode(errors='replace')})")
        end = time.time() + FTP_START_TIMEOUT
        while not ftp_ip and time.time() < end:
            servers = discover(2.0)
            ftp_ip = next((ip for mac, ip in servers.items() if same_console(debug_mac, mac)), None)
        if not ftp_ip:
            sys.exit("the console's FTP server did not answer: is C:\\OXOS\\apps\\xodk_dash.xbe on the console (it comes with the release zip)? "
                     "A 1.6 that got no network address: power it off and on.")

    start, total, files = time.time(), 0, 0
    ftp = ftplib.FTP(ftp_ip, timeout=30)
    ftp.login("oxos", "oxos")
    target = f"/E/oxos_dev/{name}"
    ftp_remove(ftp, target)
    for folder in ("/E/oxos_dev", target):
        try:
            ftp.mkd(folder)
        except ftplib.error_perm:
            pass
    for root, dirs, names in os.walk(a.dir):
        relative = os.path.relpath(root, a.dir).replace(os.sep, "/")
        here = target if relative == "." else f"{target}/{relative}"
        for d in dirs:
            ftp.mkd(f"{here}/{d}")
        for n in sorted(names):
            with open(os.path.join(root, n), "rb") as f:
                ftp.storbinary(f"STOR {here}/{n}", f)
            total += os.path.getsize(os.path.join(root, n))
            files += 1
    seconds = max(time.time() - start, 0.001)
    print(f"{files} files, {total} bytes to E:\\oxos_dev\\{name} in {seconds:.1f} s ({total / seconds / 1024:.0f} KB/s) over FTP at {ftp_ip}")
    ftp.sendcmd(f"SITE LAUNCH {target}/default.xbe")
    ftp.close()
    print(f"started E:\\oxos_dev\\{name}\\default.xbe")
    if a.no_wait:
        return
    if not wait_for_port(a.host, GDB_PORT, DEBUGGER_TIMEOUT):
        sys.exit(f"the debugger did not answer at {a.host}:{GDB_PORT} after the launch")
    print(f"debugger ready at {a.host}:{GDB_PORT}")


if __name__ == "__main__":
    main()
