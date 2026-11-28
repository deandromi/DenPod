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

`DenPod.md` is the design, the evidence and the record. Every decision, every
measured number and every refusal lives in it, next to the promise it serves. There
is no `docs/` tree, no log, no handoff file and no task tracker: their absence is a
decision, recorded in §14.13.

## Status

**Built and tested, not yet run.** Every lane is green on a Mac — `make test` and
`make checks` both exit 0 — and no image has been on a device. §14.5 keeps those
two words apart on purpose.

The document is complete as a design — sixteen sections written, §3 still open with
its three questions — and every claim in it is either measured with its method
attached or labelled as unproven.

## What it is not

Not affiliated with, endorsed by, or supported by Apple. iPod is a trademark of
Apple Inc. This is an independent project for hardware people already own.

License: GPL-2.0-or-later, as `LICENSE` states. The decoders it carries decide that;
see §12.5 and §16.4.
