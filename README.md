<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="logo-dark.png">
    <img src="logo.png" alt="DenPod" width="320">
  </picture>
</p>

*Your music, your iPod, your rules, without the hassle.*

A bootloader, firmware, and macOS companion for the iPod Classic (6th generation), written from scratch. Native HFS+, no FAT32 workarounds, no cloud, a handy companion app and extra features that Apple forgot about.

Turns out a 2007 music player doesn't need a subscription tier, a "for you" tab, or a legacy VM to sync — it just needs software that remembers where you paused.

## Status

**Built and tested, not yet run.** Everything compiles under the pinned `arm-elf-eabi-gcc 9.5.0` and passes host and QEMU checks, which means it works great on a Mac and in an emulator. It has not touched physical hardware yet; [`DenPod.md`](DenPod.md) (§14.5 & §14.7) keeps those two facts apart.

## Where everything is

| | |
|---|---|
| **The design** | [`DenPod.md`](DenPod.md) — every decision, measurement, and refusal in one file |
| **For agents** | [`AGENTS.md`](AGENTS.md) — read before touching anything |
| **Attribution** | [`NOTICE`](NOTICE) — vendored decoders, hardware references, and typefaces |

No `docs/` tree, no roadmap, no issue tracker. If a decision exists, it is in [`DenPod.md`](DenPod.md).

## Build and test

```sh
make test        # every lane's host suites
make checks      # gates, stack depth, gallery, QEMU, and the reproducible image
make -f mk/companion.mk companion-app COMPANION_CONFIG=release   # DenPod.app
