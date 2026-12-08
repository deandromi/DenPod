<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="logo-dark.svg">
    <img src="logo.svg" alt="DenPod" width="320">
  </picture>
</p>

*A new firmware and bootloader for your iPod.*

A bootloader, a firmware and a macOS companion for the iPod Classic 6th generation,
built from scratch — native HFS+, no overlay, no FAT, no cloud.

*Your music, your iPod, your rules, without the hassle.*

## Where everything is

| | |
|---|---|
| **The design** | [`DenPod.md`](DenPod.md) — one file, and the only one |
| **For agents** | [`AGENTS.md`](AGENTS.md) — read before touching anything |
| **Attribution** | [`NOTICE`](NOTICE) — the vendored decoders, hardware knowledge and typefaces |

`DenPod.md` is the design, the evidence and the record. Every decision, every
measured number and every refusal lives in it, next to the promise it serves. There
is no `docs/` tree, no log, no handoff file and no task tracker: their absence is a
decision, recorded in §14.13.

## Status

**Built and tested, not yet run.** The tree is green on the host, in the
14-subsystem ARM926EJ-S QEMU check and under the pinned `arm-elf-eabi-gcc 9.5.0`; no
image has been on physical hardware. §14.5 keeps those two words apart on purpose,
and §14.7 is the list of what waits for a device.

The document is complete as a design — sixteen sections written, §3 still open with
its three questions — and every claim in it is either measured with its method
attached or labelled as unproven.

## Build and test

```sh
make test        # every lane's host suites
make checks      # the gates, stack depth, gallery, QEMU and the reproducible image
make -f mk/companion.mk companion-app COMPANION_CONFIG=release   # DenPod.app
make -f mk/tools.mk tools-gates                                    # the repo-wide gates alone
make -f mk/tools.mk tools-release-local                            # images, manifest and SHA256SUMS
```

The device build uses the pinned compiler; `make -f mk/tools.mk tools-pin` records
which compiler this tree was measured with.

## What it is not

Not affiliated with, endorsed by, or supported by Apple. iPod is a trademark of
Apple Inc. This is an independent project for hardware people already own.

License: GPL-2.0-or-later, as `LICENSE` states, with the third-party attributions
in [`NOTICE`](NOTICE). The decoders it carries decide that; see §12.5 and §15.9.
