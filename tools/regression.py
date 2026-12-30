#!/usr/bin/env python3
"""The full regression run: the host unit tests, then every xemu test phase, with one summary (tests/README.md, "Regression run").

usage: regression.py [--mcpx-rom ROM] [--stock-bios BIOS --stock-mcpx-rom ROM] [--pages N] [--only PHASE,...]

`make -C kernel regression` runs it. Each phase's output goes to build/regression/<phase>.log, and the summary (result, checks and time per phase) is printed
and saved as build/regression/summary.txt. Every phase runs, also after a failure; a phase still running after 30 minutes is stopped (with its xemu) and
fails. Exit status 1 when a phase fails, or when test_memory's title is given fewer pages than --pages (default 16212: the stock kernel's 16216 less the 4 allowed, on a 64 MB
console, so no change loses more; the stock 4627 kernel gives 16216, spec/oxos_internal/18 §7).

  --mcpx-rom ROM   your MCPX boot ROM dump, for test_mcpx (skipped without one; never committed)
  --stock-bios BIOS, --stock-mcpx-rom ROM
                   a BIOS of your own that starts unsigned XBEs (a modified 4627 one) and the boot ROM it needs, for test_oxos_loader (skipped without them)
  --pages N        the pages test_memory must report given to the title, at least
  --only A,B       run only these phases (names as in the summary; "unit_tests" for the host unit tests)
"""
import argparse, os, re, signal, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "build", "regression")

# The xemu phases, in the order they run: `make test` also runs test_dash, test_relaunch, test_fatal and test_udf, so they are not listed again.
XEMU_PHASES = ["test", "test_mcpx", "test_exfat", "test_exfat_large", "test_lba48", "test_fatx_layouts", "test_extensions", "test_format", "test_upload",
               "test_iso", "test_encoders", "test_controller", "test_usb", "test_boot_video", "test_gdb", "test_gdb_extension", "test_gdb_network",
               "test_crash_dump", "test_kernel_from_disk", "test_oxos_loader", "test_power_cut", "test_disk_check", "test_conformance", "test_memory"]


# Started from `make regression`, the environment carries make's command-line variables (MAKEFLAGS): MCPX_ROM would reach every phase and boot them all
# through the MCPX ROM instead of OXOS's own reset code. Each phase gets only what this script passes it.
MAKE_VARIABLES = ("MAKEFLAGS", "MFLAGS", "MAKEOVERRIDES", "MAKELEVEL", "MCPX_ROM", "STOCK_BIOS", "STOCK_MCPX_ROM", "ONLY")


# Minutes a phase may take before it is stopped and fails. The longest, test_exfat, takes about 8; the limit is for a phase that would otherwise wait for ever
# (an xemu that froze while a test waited on something other than its QMP answer, which the tests time out themselves).
PHASE_LIMIT_MINUTES = 30


def run_phase(name, command, log_path):
    """Run one phase; return (exit status, seconds, its output, whether it was stopped at PHASE_LIMIT_MINUTES)."""
    start = time.monotonic()
    env = {key: value for key, value in os.environ.items() if key not in MAKE_VARIABLES}
    # Its own process group, so that stopping it also stops the make, test script and xemu under it.
    proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                            start_new_session=True)
    stopped = False
    try:
        output, _ = proc.communicate(timeout=PHASE_LIMIT_MINUTES * 60)
    except subprocess.TimeoutExpired:
        stopped = True
        os.killpg(proc.pid, signal.SIGKILL)
        try:
            output, _ = proc.communicate(timeout=30)
        except subprocess.TimeoutExpired:  # something outside the group still holds the output open
            output = ""
        output += f"\n{name}: stopped after {PHASE_LIMIT_MINUTES} minutes\n"
    with open(log_path, "w") as log:
        log.write(output)
    return proc.returncode, time.monotonic() - start, output, stopped


def check_unit_tests(output):
    """The unit tests' own counts: (passed, failed)."""
    passed = re.search(r"\[  PASSED  \] (\d+) tests?", output)
    failed = re.search(r"\[  FAILED  \] (\d+) tests?", output)
    return int(passed.group(1)) if passed else 0, int(failed.group(1)) if failed else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--mcpx-rom", help="MCPX boot ROM dump for test_mcpx")
    parser.add_argument("--stock-bios", help="a BIOS that starts unsigned XBEs, for test_oxos_loader")
    parser.add_argument("--stock-mcpx-rom", help="the MCPX boot ROM --stock-bios needs")
    parser.add_argument("--pages", type=int, default=16212, help="pages test_memory must report given to the title, at least")
    parser.add_argument("--only", help="comma-separated phases to run")
    args = parser.parse_args()
    only = set(args.only.split(",")) if args.only else None
    os.makedirs(OUT, exist_ok=True)

    phases = [("unit_tests", [os.path.join(ROOT, "tools", "unit_tests.sh")], "")]
    for name in XEMU_PHASES:
        command = ["make", "-C", os.path.join(ROOT, "kernel"), name]
        if name == "test_mcpx":
            if not args.mcpx_rom:
                phases.append((name, None, "no MCPX ROM (MCPX_ROM=...)"))
                continue
            command.append(f"MCPX_ROM={os.path.abspath(args.mcpx_rom)}")
        if name == "test_oxos_loader":
            if not (args.stock_bios and args.stock_mcpx_rom):
                phases.append((name, None, "no stock BIOS (STOCK_BIOS=... STOCK_MCPX_ROM=...)"))
                continue
            command += [f"STOCK_BIOS={os.path.abspath(args.stock_bios)}", f"STOCK_MCPX_ROM={os.path.abspath(args.stock_mcpx_rom)}"]
        phases.append((name, command, ""))

    rows, failed_any, total_start = [], False, time.monotonic()
    for name, command, missing in phases:
        if only and name not in only:
            continue
        if command is None:
            rows.append((name, "skipped", "", 0.0, missing))
            print(f"{name}: skipped, {missing}", flush=True)
            continue
        print(f"{name}: running", flush=True)
        status, seconds, output, stopped = run_phase(name, command, os.path.join(OUT, f"{name}.log"))
        note = f"stopped after {PHASE_LIMIT_MINUTES} min" if stopped else ""
        if name == "unit_tests":
            passed, failed = check_unit_tests(output)
            checks = f"{passed} tests"
            ok = status == 0 and passed > 0 and failed == 0
        else:
            passed, failed = output.count("[PASS]"), output.count("[FAIL]")
            checks = f"{passed} checks"
            ok = status == 0 and failed == 0 and "RESULT: FAIL" not in output
            if name == "test_memory":
                pages = [int(p) for p in re.findall(r"given to the title: (\d+) pages", output)]
                note = (note + "; " if note else "") + f"given to a title {min(pages) if pages else 'not found'} pages (need {args.pages})"
                ok = ok and bool(pages) and min(pages) >= args.pages
        if failed:
            checks += f", {failed} failed"
        result = "PASS" if ok else "FAIL"
        failed_any |= not ok
        rows.append((name, result, checks, seconds, note))
        print(f"{name}: {result} ({checks}, {seconds:.0f} s){' ' + note if note else ''}", flush=True)

    total = time.monotonic() - total_start
    lines = [f"OXOS regression run, {time.strftime('%Y-%m-%d %H:%M')}, {total / 60:.1f} min: {'FAIL' if failed_any else 'PASS'}",
             f"{'phase':<17} {'result':<8} {'checks':<22} {'time':>7}  note"]
    for name, result, checks, seconds, note in rows:
        lines.append(f"{name:<17} {result:<8} {checks:<22} {seconds:>6.0f}s  {note}")
    lines.append(f"logs: {OUT}")
    summary = "\n".join(lines) + "\n"
    with open(os.path.join(OUT, "summary.txt"), "w") as f:
        f.write(summary)
    print("\n" + summary, end="")
    sys.exit(1 if failed_any else 0)


if __name__ == "__main__":
    main()
