# Contributing to OXOS

Pull requests are welcome. This page is the short version of the project's rules; [`CLAUDE.md`](CLAUDE.md) has all of them,
[`docs/cpp_style.md`](docs/cpp_style.md) the code style and [`kernel/README.md`](kernel/README.md) the build.

## Where a change goes
- Fork the repository, branch from `dev-main`, and open the pull request into `dev-main`.
- `main` holds releases only. It changes only when the maintainer merges `dev-main` into it for a release, so no pull request
  targets `main`.

## What a change needs
- **It builds and passes the tests it touches:** `tools/unit_tests.sh` after every kernel change, and the xemu phases that cover
  the change ([`tests/README.md`](tests/README.md)).
- **The style guide:** C++23 as `docs/cpp_style.md` says, and plain GNU make for the build.
- **A commit message of one short sentence** that says what changed and why, with no body.
- **How it was tested, in the pull request:** in xemu, on a console, or both, and on which console revision.

## Clean room and licences
- **No Microsoft code, in any form.** OXOS's behaviour comes from the specifications in [`spec/`](spec/README.md) and from
  observing hardware ([`dmca_compliance.md`](dmca_compliance.md)). Never contribute anything read, copied or adapted from leaked
  Microsoft Xbox or XDK source, from binaries built from it, or from disassembly or decompiler output.
- **Open-source code** may be used when its licence is compatible with OXOS's GPL-2.0 (GPL-2.0, MIT, BSD, zlib and the like),
  with attribution: keep its copyright lines and licence text, and list it in
  [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md). Never GPL-3.0-only, non-commercial or unclear licences.
