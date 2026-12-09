<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="logo-dark.png">
    <img src="logo.png" alt="DenPod" width="320">
  </picture>
</p>

*Your music, your iPod, your rules, without the hassle.*

A bootloader, firmware, and macOS companion app for the iPod Classic (6th generation), written from scratch. Native HFS+, no FAT32 workarounds, no cloud, a handy companion app and extra features that Apple forgot about. A music player doesn't need advertisements, recaps of your listening history or a tendency to promote you artists through algorithmic nonsense!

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
