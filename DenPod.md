# DenPod — the design of a new bootloader and firmware for the iPod Classic 6G

> Status: complete. §0 to §16 written and settled, §17 and both appendices rejected and recorded as such. Every lane is built and tested; iPod Classic 6G hardware run recorded in §14.6 (§14.5).
> Revision: 88 · ec7cc53 · 2026-12-29
> This file becomes `DenPod.md` at the root of the new repository.

---

## 0. What this document is

### 0.1 Purpose

This document is the design of a new bootloader, firmware and companion app for
the iPod Classic 6th generation. It starts from the parts of the previous work
that are worth keeping and from nothing else.

It exists for one reason: **so that one person can carry an entire product in
their head.** Everything in it is meant to be read, argued with and remembered.
Anything not written here is, by definition, not decided.

It replaces the previous documentation set rather than continuing it. That set
grew to 33,222 lines, 164 task numbers and 66 decision numbers, and at that size
it stopped being a design tool and became a compliance exercise. The failure was
not the thinking; it was the shape.

### 0.2 The premise this document refuses

The previous work was built on an assumption that has to be said out loud
before it can be refused: **that a firmware which compiles, boots and passes its
tests is a good firmware.**

It is not. That describes a machine that works, not a product anyone wants to
hold. A person does not experience a memory map, a transaction engine or a test
suite. They experience what is on the screen, what happens when they turn the
wheel, how long it takes before the first note plays, and what the thing does
the day it breaks. Code that runs is the entry price, not the achievement.

This document therefore treats the experience as a design subject in its own
right — with the same rigour, the same evidence and the same willingness to say
no as the machine underneath it. The device and the companion are one product,
and neither is finished while the other is an afterthought.

### 0.3 What this document is not

- Not a task list, a backlog or a roadmap with dates.
- Not a changelog, a work log or a handoff.
- Not a status dashboard. There is no progress to report, only decisions.
- Not a session ritual. No brief at the start, no entry at the end.
- Not a copy of any external document, paper or vendor specification. Those are
  referenced, with one sentence saying why they matter.
- Not a compatibility statement for any other project's formats, themes or
  plugins.
- Not a place where the companion app is plumbing. Anything a person has to do
  outside the device is part of the design, not an integration detail.

If something in here starts to look like one of the above, it belongs somewhere
else, and the section has drifted.

### 0.4 How it gets written

1. **One section at a time.** A section is written only after it has been
   discussed to the point where what remains is wording, not disagreement about
   what to do.
2. **Nothing is written ahead.** Sections are not pre-filled, sketched or
   outlined beyond the one-line summaries in §0.8. The contents table names
   sections before their content exists; nothing else does.
3. **Writing is authorised per section.** No section is elaborated on the
   writer's own initiative, however obvious it looks.
4. **Every section ends in exactly one marker** (§0.5). A section without a
   marker is unfinished, whatever else it contains.
5. **Reopening a settled section reopens everything below it.** Before writing
   again, the sections that depended on it are read again. The order in §0.8 is
   a dependency chain, not a reading order.
6. **Length is not capped; speculation is.** The protection against becoming an
   archive is rule 2, not a page limit. A long section that was argued into
   existence is fine. A short one that was filled in ahead of time is not.
7. **The experience is never deferred.** There is no "we will make it nice once
   it works" phase. A section in Part I is decided with the same rigour as one
   in Part II, and it is not allowed to wait for Part II to be finished.

### 0.5 Conventions

**Markers.** Exactly three:

| Marker | Meaning | What it must also say |
|---|---|---|
| `OPEN` | Undecided. | What evidence or argument would settle it. |
| `SETTLED` | Decided. | What it costs, and what it forbids. |
| `REJECTED` | Considered and refused. | One line of why. |

A decision without a stated price is a wish. That is why `SETTLED` carries two
extra obligations: **what it costs** and **what it forbids**. A section that
cannot name either has not really decided anything.

**Two vocabularies.** Part I is written in the vocabulary of the person holding
the device: what they see, what they press, what happens, how long it takes.
Part II is written in the vocabulary of the machine. A Part I section that
drifts into registers, APIs or layer names has stopped describing the product.

**Names, not numbers.** Decisions are referred to by name — "the recovery
model", "the wall" — never by an identifier like `D-54` or `T-109`. There is no
numbering scheme for decisions and there will not be one. A person cannot think
in numbers, and a document that forces them to is a document nobody uses.

**Evidence.** Every claim about hardware, timing or a device carries a source
path in the repository or a recorded device run. Without one, the word
`unconfirmed` appears on the same line. A claim that is merely plausible is
marked as such.

Every claim about the *experience* carries its own kind of evidence: a render, a
sequence of screen states, a measured time on the device, or a recorded device
run. "It will feel fine" is not evidence, and neither is a feature that exists
only in a list.

**Rejected ideas** keep one line of why, so they do not return every month. The
debate that produced them stays in conversation and is not recorded here.

**Language.** English throughout, including identifiers, code comments and
commit messages.

### 0.6 Three axioms

Not decisions, because they cannot be argued away. They are the reason the rest
of the document is allowed to be radical.

1. **A person's music is the most valuable thing in the system.** Any design
   that could lose it has already failed, regardless of how well it works.
2. **The device must be usable without being taught.** If a screen needs an
   explanation, the screen is wrong.
3. **Every claim needs evidence, and "it compiles" is not evidence.**

### 0.7 How to read it

The document has a frame and two halves.

**The frame** is §1 and §2. The wall is what cannot be chosen; the promise is
what we choose to guarantee. Everything else hangs from those two.

**Part I — The instrument** is what a person experiences: the journeys, the
device, the look, the input, the companion, and the day it breaks.

**Part II — The machine** is what makes that possible: storage, boot flow,
architecture, language, verification.

Within each part, sections are ordered by **how expensive it is to change your
mind later**, most expensive first. That is a scheduling rule, not a judgement
about importance: the look is cheap to change and it is still the product. The
wall is first because it cannot change at all, and the name is last because it
can change in an afternoon.

The order is also the dependency chain. §1 constrains everything. §2 constrains
storage, recovery and everything the experience is allowed to assume. No later
section may quietly contradict an earlier one.

### 0.8 Contents

**Frame**

| § | Section | What it will decide | Status |
|---|---|---|---|
| 1 | The wall | The machine and its three missing accelerators, 64 MiB of DRAM with the division deferred, the measured 126 KiB bootloader ceiling, and the one remaining unknown. | `SETTLED` |
| 2 | The promise | The fixed slogan and what it commits us to: what it guarantees, what it refuses, and what it asks of the person using it. Everything below inherits it. | `SETTLED` |

**Part I — The instrument**

| § | Section | What it will decide | Status |
|---|---|---|---|
| 3 | The people and the journeys | Who this is for, and the four journeys end to end. Decides what the product has to feel like before anything below it is designed. | `SETTLED` |
| 4 | The device experience | The root, the screens, the four-screen depth rule, the now playing stack, the button matrix, sorting, and what is deliberately absent. | `SETTLED` |
| 5 | Visual design | The museum principle, Playfair and IBM Plex Sans with the optical-size rule, the isometric room and its dithered fade, the grid and type scale, three densities, colour roles, and the space reserved for editorial text. | `SETTLED` |
| 6 | Interaction and input | The wheel's acceleration and its ceiling, the letter ladder, what moves versus what is chosen, the full button matrix per screen, the carried row in the queue, the hold switch and sleep, and the 33-millisecond rule. | `SETTLED` |
| 7 | The companion | macOS and SwiftUI with Liquid Glass on the chrome only, ad-hoc signing and the Homebrew path, one library rather than two, the connected count, the sync and its arithmetic, all three update flows, and the privileged helper. | `SETTLED` |
| 8 | When it breaks | Three kinds of failure and their owners, the room and the one sentence, the reason record, service mode and the repair gates, the single gated format, safe mode's thirteen-second hold, the mirrored room in the app, and the five-to-fifteen-minute risk budget. | `SETTLED` |

**Part II — The machine**

| § | Section | What it will decide | Status |
|---|---|---|---|
| 9 | Storage | Four things on the disk and the one the device writes, the partition map, why HFS+ stays, the write-once music volume, the append-only state partition, the boot records that remove HFS+ from the boot path, block sizes at 4 TB, and 64-bit sectors. | `SETTLED` |
| 10 | Boot flow | The three-stage chain, the boot partition's two masters, the verification list, one key, `trying`/`good`/`failed`, the 300 ms and 2 s and 100 ms budgets, what is drawn and never drawn, the ordering rule, and the hard timeouts. | `SETTLED` |
| 11 | Audio | Six formats and the ones refused, fixed point and the bit-exact claim it buys, 32, 44.1 and 48 native with no converter in the firmware, 16-bit, the buffer sized in seconds, real gapless, the lazy seek table, the codec's three volume stages and which one is the volume knob, the equaliser's headroom, ReplayGain off by default, the sliced decoder that never freezes the interface, and the undocumented registers the codec needs. | `SETTLED` |
| 12 | Architecture | Six layers and a second program, the abstraction line and the include allow-list that enforces it, the MMU as a cacheability table with an uncached aliased DRAM, where reuse stops and the licence consequence of the decoders, the folder layout, why the old seven-region map failed, four regions where every number carries a status, the audio ring, no heap, one thread, I/O as state machines, the page cache and its bypass, what the bootloader may contain, the ABI, one framebuffer redrawn by dirty rows, and the fake HAL that makes it testable. | `SETTLED` |
| 13 | Language per layer | C99 everywhere on the device with C++ and Rust refused and the reasons stated, assembly on a closed list, no recursion, the banned constructs, fixed-width types at every boundary, the proven warning set with `-Wconversion` and its trap, the five checks the build runs, the measured 8,976-byte ed25519, the pinned compiler, a hand-written build, Python for the host, and one header per module. | `SETTLED` |
| 14 | Verification | Evidence as a number plus its method plus a command, the three conditions of `SETTLED` and its reversibility, the owner as the only one who closes a section, *tested* versus *run*, the two-row device matrix and the fourth generation that gets no row, the list of what is waiting for a bench, the crash matrix that shrank to two cases, the closed list of fourteen suites, counters behind every performance number, the reproducible build, what is not evidence, and one file instead of five. | `SETTLED` |

**Closing**

| § | Section | What it will decide | Status |
|---|---|---|---|
| 15 | Name and identity | DenPod, and why the two halves of the name are the two halves of the product. Two spellings and never a third, the `den_` prefix on every public symbol, files named after the product and not the function, `DenPod 0.0.0` with semver's meanings fixed in advance, one About row and one place a version appears, the slogan kept with nominative use recorded, the room as the logo, GPL-2.0-or-later with a NOTICE and without a code of conduct, the repository, the app, the eleven names it was almost called, and the clearance this section cannot give. | `SETTLED` |
| 16 | Carried over | The measured inventory of 121 files and 81,000 lines, three levels of carrying, decoders as code and the three formats written new, the HFS+ reader carried and its writer deleted, the HAL as knowledge, the verification carried and the flow rewritten, the transport that §7.7 and §9.4 had already implied and nobody had said, two test suites with their subjects, six areas left behind as design changes, 33,222 lines of documentation that do not cross, and the tools and the donor. | `SETTLED` |
| 17 | Rejected | **Rejected as a section.** Every refusal already sits in the section that made it, in its own forbids block, and a second ledger would repeat fifteen of them in a sixteenth place. Keeping the row is the point: a section about rejections that was itself rejected is the only honest way to record it. The one thing it would have held that is nowhere else — the names — moved into §15.13. | `REJECTED` |
| A | Playground | **Rejected.** A page for ideas that are not decisions is where a design document drifts into a notebook, and §14.13 already refuses a second place to write things down. The ideas were used instead: proposed, then accepted or refused — which is where the eleven names of §15.13 came from. | `REJECTED` |
| B | Open questions | **Rejected.** Every open question is already recorded where it blocks something — §3.9, §12.8, §14.7, §15.12 — and that is the only place it can be read next to what it blocks. An index of them would be the second file §14.13 refuses. | `REJECTED` |

---

## 1. The wall

### 1.1 What belongs on this page

This page holds what cannot be chosen: what the machine is, what it will not do,
and how much room there is. Every later section leans on it.

Two rules make it useful.

**Every line carries a source** — a path in the old repository, a published
document, or a recorded run. If no source exists, the line says so.

**No choice may be listed here.** A preference dressed as a hardware fact becomes
unarguable, and the earlier version of this project did exactly that: it listed
"filesystem: HFS+ v4 native only" among the *hardware constraints*. That is a
decision, and it belongs in §9.

### 1.2 The machine

| Fact | Value | Source |
|---|---|---|
| SoC | Samsung S5L8702 — shared by every Classic variant, 6G through 7G | community documentation; Rockbox's single `ipod6g` target |
| Core | ARM926EJ-S, ARMv5TE, built `-marm`, soft-float | `firmware/Makefile` |
| FPU | **none** | see below |
| Integer divide | **none** — division is a library call | ARMv5 architecture |
| Atomics | **none** — no `LDREX`/`STREX` | ARMv5 architecture |
| DRAM | 64 MiB, `0x08000000`–`0x0c000000` | `firmware/board/6g/memory_map.h` |
| Panel | 320×240, RGB565 | `firmware/hal/6g/lcd.h` |
| Audio | CS42L55 over I2S with DMA | `docs/firmware-architecture.md` §2.3 |
| Storage | ATA, 512-byte logical sectors, LBA48 | same |
| Input | click wheel, five buttons, hold switch | `firmware/hal/6g/buttons.h` |
| Wheel | polled once per main-loop pass, no interrupt | same |
| Network | none, at all | the board |
| First stage | Apple NOR path; bootloader changes are DFU only | `bootloader/DFU.md` |

**The three "none"s are the important row.** This is an integer, single-core
machine with no floating point, no hardware division and no atomic operations.
Every one of those is something a modern design quietly assumes it has, and none
of them is here. Fixed-point arithmetic with multiplication by reciprocal, a
single thread of control, and no lock-free structures anywhere — that is the
shape of every algorithm in this project, in advance.

**On the FPU.** The ARM926EJ-S core has none; VFP is an optional coprocessor that
the SoC vendor may or may not attach, and ARM's own *development chip* for the
core includes a VFP9-S, which is why much of the public writing on the subject
says the opposite. For this chip the evidence points one way: the published
S5L8702 descriptions list flash, LCD and USB controllers and no floating point;
the block inventory that the community's QEMU model had to implement contains no
VFP; and Apple's Cover Flow on this device is fixed-point ARM assembly. Rendering
a cover in fixed point is not what anyone does with an FPU available. The design
therefore proceeds as if there is none. That is also the safe side: assuming none
and being wrong costs speed, while assuming one and being wrong traps on the
first float. A twenty-line probe image settles it permanently whenever a device
is on the bench.

### 1.3 The memory

**64 MiB of DRAM, every byte of which has to be accounted for.** How it is
divided — image, kernel, UI, audio, database, reserve — is a decision, and it
belongs in §12. The wall states the total and nothing else, because the earlier
map was a chosen budget that had been written down as if it were a measurement.

### 1.4 The bootloader's ceiling

The one genuinely measured limit in the project:

```text
SRAM window 0x22020800 - 0x22040000     129,024 bytes  (~126 KiB, on-chip SRAM)
MOVE        0x22020800 - 0x22038000      96,256 bytes  (loaded image)
TTB         0x22038000 - 0x2203c000      16,384 bytes
STACK       0x2203c000 - 0x22040000      16,384 bytes
```

The 129,024-byte window is the whole allocation, not the payload ceiling. The
loaded `.text`, `.rodata` and `.data` must fit in MOVE's 96,256 bytes; `.bss`
also lives in MOVE and is checked separately by the linker. TTB and stack occupy
the remaining 32,768 bytes and are not part of the `.ipod` payload.

Measured images already built against it (`bootloader/artifacts/README.md`):

| Image | Size | Spare | What it did |
|---|---|---|---|
| read-only diagnostic | 67,144 bytes | 61,888 | HFS+ read, manifest, ed25519 and certificate, splash, report |
| USB disk mode | 108,296 bytes | 20,728 | handed the raw disk to a host as a LUN, nothing else |
| inner-image write diagnostic | 110,920 bytes | 18,112 | wrote inside one preallocated file |
| outer-volume write diagnostic | 110,408 bytes | 18,624 | wrote one test file after gates |

These are **not alternatives to pick from.** They are evidence about what each
capability costs. A single bootloader that both loads a verified image and offers
a service mode when it cannot must therefore be assumed to sit near the top of
the wall, not in the middle of it — and §10 has to design it as the small program
it is.

### 1.5 The one thing still unknown

**What Apple's first stage requires of the image it loads** — header, checksum,
partition type, length. Nobody has written it down. Today the loader reaches
firmware through the filesystem, which means the requirement is inferred from a
device that boots rather than known from a specification.

This is the only genuinely unverified item left, and it is settled by reading the
first stage or by a controlled experiment on a 6G — not by an argument.

### 1.6 What is not on this page

Frequently mistaken for constraints, and none of them belongs here: the
filesystem, the image format, the manifest layout, the boot-state record, the
programming language, the typeface, the sorting rules, the memory map. Those are
decisions. Listing them here would quietly turn them into walls.

**Status: `SETTLED`**

**What it costs.** A 126 KiB ceiling that a load-and-service bootloader will
nearly fill, and three missing accelerators that every algorithm has to be
designed around rather than discovered to miss. Two of the numbers behind those
costs come from images that did less than the design now asks for, so the margin
is smaller than the table suggests.

**What it forbids.** Nothing chosen may be added to this page. No algorithm may
assume a floating-point unit, a hardware divide or an atomic instruction. And no
future section may treat the old memory map as if the machine imposed it.

---

## 2. The promise

### 2.1 The sentence

> **Your music, your iPod, your rules, without the hassle.**

This is fixed. It is not to be reworded, shortened or improved. Everything below
is what it commits us to.

### 2.2 What each clause binds us to

**"Your music"** — the music belongs to the person, not to us. It is never
uploaded, never re-hosted, never re-encoded without being asked, never counted
for anyone else's benefit. Whatever the person puts on the device stays theirs,
and it is the one thing the design may never risk.

**"Your iPod"** — the device belongs to the person holding it. They may put
their own files on it, look at what is inside, replace what they like, and take
the music off again in full. No lock-in, no proprietary export, no "contact us
to recover your library".

**"Your rules"** — where the product offers a choice, the choice is the
person's and it is remembered. That is why settings exist at all, and why they
are few: every setting is an admission that a different way of listening is
legitimate.

**"Without the hassle"** — the operational half. Nothing requires teaching,
nothing requires a manual, and nothing requires a second device to be
understood. The measure is §3.2's ease axiom: if a screen needs an explanation,
the screen is wrong.

### 2.3 What it guarantees

Four promises, and every one of them is about something *not* happening:

1. **It plays.** Press, and it plays, from where it was.
2. **It is where you left off.** No home screen to return to and no session to
   restart (§3.3).
3. **It cannot lose the music.** The recovery model (§8) and the storage design
   (§9) are bound by this, not merely informed by it.
4. **It never takes your attention.** No badge, no notification, no upsell, and
   no suggestion while something is playing.

### 2.4 What it refuses

- An account with us, ever. A service the person chooses to connect keeps its
  own account; we hold no identity.
- Any interruption the person did not ask for.
- A suggestion inside the listening surface. Discovery belongs to browsing; it
  never talks over the music.
- Anything that touches the music in order to make the product look better.
- Telemetry, and any use of the network that is not one of the named exceptions
  (§2.6, §3.10).

### 2.5 What it asks of the person

A promise has a second half, otherwise it is a boast. This one asks exactly two
things:

1. **You bring your music.** Where it comes from is your business, not ours.
2. **You are responsible for whether it can be played.** If a file is
   protected, the honest answer is that it cannot be played; the product
   acquires, unlocks and circumvents nothing (§3.10).

### 2.6 What the promise permits, and where the line is

This promise is easily mistaken for austerity. It is not — and that was the
single most useful thing learned while writing it. **Anything that serves
listening is welcome; anything that competes with listening is not.** That one
test decides most feature arguments without a further debate.

**Permitted.** An equaliser, gapless playback, crossfade, a "recently added"
list, a sleep timer, a format-and-bitrate readout that can be switched off,
lyrics beside the playing screen, search by first letter on the wheel, podcasts,
audiobooks, games, and an opt-in scrobbling link in the companion.

**Refused.** A badge or a count for new music. A suggestion inside the queue.
Ratings as a system one has to maintain. Anything that reports on the person
without being asked.

**Not yet decided.** Favourites or ratings (future), spoken menus (future), and
album art in list views, which depends on §5.

**Scrobbling is one of the named exceptions**, not an oversight: it is off until
the person turns it on, for a service of their choosing, and what it sends is
listening history and nothing else (§3.10).

### 2.7 What this section hands to the rest

- **§3.10 gains a third named exception.** Usage reporting is permitted when the
  person switched it on for a service they chose. The conditions are written
  there, once.
- **§9, the device keeps its own listening history.** Play counts, the last
  position in every item, and timestamps live on the device. A device that is
  used away from a computer would otherwise lose every evening of listening
  since the last sync. The companion collects it on sync and forwards it only if
  the person asked.
- **§9 and §8, history is the only thing the device writes on its own.** It goes
  in an append-only region, and corruption there may never reach the music. That
  is a hard boundary, not a preference.
- **§15, "your iPod" is a trademark.** The slogan names Apple's product. On a
  personal device that is the owner's call; for anything published, §15 has to
  settle it.

**Status: `SETTLED`**

**What it costs.** A promise this broad forbids more than it enables. No
account, no interruption, no suggestion while something plays, no telemetry
beyond one opt-in, no mechanism named in the sentence itself. Every later
section pays for that, and some good ideas will be refused because of it.

**What it forbids.** The sentence is fixed. Scrobbling is opt-in and off by
default. The device keeps its own history. And no later section may quietly
reintroduce an account, a badge, or a network channel that is not on the named
list in §3.10.

---

## 3. The people and the journeys

*Written out of order: §1 and §2 do not exist yet. If §2's promise contradicts
anything below, this section is reopened rather than patched — rule 5 of §0.4
applies and that is expected, not a failure.*

### 3.1 Who this is for

One audience, not a market segment: **someone who cares about music.** The
audiophile, the tinkerer, the engineer and the person who has never once thought
about how a device works are all inside that one sentence, and the design is
never allowed to ask anyone which of them they are.

Two consequences, and they pull in opposite directions on purpose:

- **Nothing may require technical knowledge.** No screen may use a word a
  person would have to look up. There is no point in the product where knowing
  what firmware, a partition or a codec is, is a prerequisite for hearing music.
- **Nobody is talked down to.** The depth exists — settings, debug information,
  the full library, the file names — it just is not in the way. A person who
  wants to know what is happening can find out; a person who does not never
  has to.

The measure of success is not that a beginner can use it. It is that the same
screen satisfies both people without changing.

### 3.2 What the product is measured by

Four values. No single one may be optimised at another's expense for long, and
when they genuinely conflict, the tie-break is §2's promise, not this list.

**Efficiency.** The fewest actions and the shortest time between wanting music
and hearing it. Its proxy number is *pocket to sound*: press, and it plays.
Everything that adds a press before that number has to earn its place.

**Ease.** No screen needs an explanation and no person needs teaching. This is
axiom 2 of §0.6, and in practice it is a hard constraint on §4 and §5: if a
screen cannot be understood without a sentence of explanation, the design is
wrong, not the explanation.

**Battery.** Every visual decision has an energy price, and it is paid in the
same currency as listening time. A beautiful screen that halves the battery is
a bad screen, however good it looks in a render.

**Eudaimonia.** The device should leave the person better off than it found
them. Operationally that means: it never creates anxiety, never demands a
decision it was not asked for, never takes attention it was not given. It is a
place to rest rather than a feed. This is the value that decides most of the
later arguments — it is why there is no network, no notification, no account
and no "an update is available".

### 3.3 Where the device is, and why it almost never boots

The device has **no home screen it must return to.** It returns to the last
context: the list that was being browsed, the track that was playing, the room,
a game. Waking it up is not a new session, it is a continuation.

A visible start-up sequence exists in exactly three cases:

1. the device is coming out of Apple's Disk Mode;
2. the device was completely empty;
3. the device was just unplugged from the companion.

In every other case — including waking from sleep — there is no start-up
sequence at all. Sleep is invisible in both directions, and that is a
requirement rather than a nice-to-have: the moment a person sees a logo before
their music, the device has become a computer.

This is the structural decision behind journey 3 below, and it is the reason
§10 will be written as a boot *flow* and not a boot *screen*.

### 3.4 Journey 1 — the first time it is switched on

An empty device shows **a large empty space with a small room in the middle.**
The room fades from red to white and back to red, slowly, without ever stopping.
There is nothing else on the screen: no wizard, no language question, no device
name, no clock.

The room is the message. The words are its caption — that there is no music
yet, and that a computer is needed to put some there. If the storage itself is
not in order, the same space and the same room fade blue to white instead, with
an error code beneath (see journey 4).

Nothing is asked. There is no "format?", no welcome, no account, no tour.

### 3.5 Journey 2 — getting music onto it

**The physical act.** A cable goes in. The companion notices the device, plays
an animation, and enters a connected mode. From that moment the person works on
the computer, not on the device.

**Accumulating intent.** In the bottom-left corner the companion counts pending
changes, summed across every kind: music, games, settings, podcasts, audiobooks.
It is a count, not a list, until the person asks for detail. Nothing is written
to the device while the count grows — the person is free to change their mind,
add another album, mark three more files, and only then decide.

**Files the device cannot play** are marked in yellow-orange the moment they are
selected, with an offer to convert them to AAC or ALAC. They are never silently
skipped, and they are never discovered later during playback.

**The press.** One button, once, and everything queued goes at once.

**Speed is the whole point.** The transfer is as fast as the device can possibly
manage. Elegance is not allowed to cost a second here.

**What the device shows meanwhile.** The same large empty space with the same
room in the middle. Music bubbles rise from the room, and the space fills with
a green bar showing progress. The companion refuses new syncs while it is busy;
its bottom-left button grows slightly to offer details, and the button's colour
is that same green, showing the same progress.

**Interruption.** The sync remembers exactly where it stopped. If the cable
comes out, reconnecting offers to resume with a small prompt above the sync
button — no scolding, no "your library may be damaged", no starting over.

**Incremental by default**, full only when the person asks for it.

**The price.** While a sync runs, the device is not a player. It shows status
and nothing else. A large sync is therefore listening time lost, and that is
accepted deliberately: an unambiguous state is worth more than a device that
does two things badly at once.

### 3.6 Journey 3 — a day of listening

**From the pocket.** Press, and it is where it was. If it was playing, the
playing screen. If it was browsing, the same list at the same place. It does not
go home first.

**What the library offers.** Albums, artists, playlists, podcasts and
audiobooks. Games live beside the music as their own place, not as an axis of
the library.

**When the person stops touching it.** The screen goes dark after 30 seconds.
After 1.5 minutes of no interaction the device goes into a deep sleep that saves
energy, and that sleep is invisible: no animation, no delay, no logo on the way
back out.

While music is playing the device never powers down, and the screen going dark
never interrupts playback. The wheel and the buttons are dead while the hold
switch is on, including the wheel, and the screen stays dark.

**The cable goes in while music plays.** The room appears in the empty space,
but the green fill now means something else: it rises to show the battery. At
the top, what is playing. A single press dismisses it, and 30 seconds later it
returns.

That reuse is the point and it is deliberate: **one fill, one meaning that
adapts to context** — progress while syncing, charge while plugged in. A person
learns it once.

**The device never does something it was not asked to do.** No shuffle turning
itself on, no volume that moves, no screen that jumps. If a use case ever needs
an exception, it needs the person's consent first.

### 3.7 Journey 4 — the day something breaks

The same large empty space, the same room in the middle, this time fading blue
to white and back. Beneath it the error code, and beneath that one plain
sentence: whether this is total corruption, or whether the music is intact.

The device's job in a failure is to be honest and to not make it worse. It is
not to repair itself, and it is not to explain itself in a language only an
engineer reads.

The companion is the rescuer in most cases, though not always: when the storage
and the files are still readable, the device can fall back to a severely limited
interface that plays music and nothing else (§8.9). What it does *not* do is ask
the person to format, erase, "repair", open a terminal or install a driver — with
one gated exception for the very first installation, in §8.8.

The worst outcome that is acceptable: the player is unusable until the companion
can reach it again, and the music is still there.

### 3.8 What this section hands to the rest

- **§5, two layers.** *The room* is the ambient layer: empty, error, syncing,
  charging. *The instrument* is the layer where there is something to navigate:
  lists, text, browsing. The room appears when there is nothing to do; the
  instrument appears when there is. The tone is generous, calm and rich, with
  Roon as the reference — which supersedes the austere, hairline-only instinct
  of an earlier draft.
- **§6, one gesture learned once.** The fill that means progress also means
  charge. Sequencing and reuse matter more than novelty.
- **§7, the companion mirrors the device.** The same language, the same
  gestures, the same restraint — and neither ships before the other is finished.
- **§7, the named network exceptions.** Podcasts, audiobooks, cover art and
  editorial text, update checks, opt-in scrobbling and opt-in lyrics lookup;
  everything else stays closed. The boundary is in §3.10 and belongs in §7 in
  full, because a boundary that is only written once will be widened by
  accident.
- **§9, the limit is not only bytes.** 1 TB on a spinning disk and 4 TB on
  flash, and the spinning disk is the constraint that will be felt, because a
  slow disk is experienced as a slow device.
- **§10, boot is visible in three cases only**, listed in §3.3.

### 3.9 Open, blocking

1. **How many objects at 1 TB and 4 TB?** The bytes are given; the item count is
   not, and it is the number the interface actually has to survive. For scale: at
   roughly 5 MB a track, 1 TB holds about 200,000 items; at roughly 30 MB a
   track, 4 TB holds about 130,000. Either way this is a few hundred thousand,
   not twenty thousand. Settled by one number per medium.

   Measured on host (`2026-12-08`, *tested* — never *run*, §14.5; question stays
   `OPEN` pending owner decision per §14.4): `make -f mk/storage.mk
   storage-measure` over 250,000 records (37.8 MiB DNIX) opened in 1,000 ns
   (2 bypass reads, 728 bytes), browsed all 250,000 positions in 13,612,000 ns
   (17,000,000 bytes through the 64-slot cache, 215 permille miss, 0 out of
   order), and ran its first anchor seek in 2,000 ns (6 reads); `swift test
   --package-path companion --filter IndexScaleTests` built and verified 200,000
   Swift-written records through the C reader in 0.6 s (24,020,000 bytes,
   2 bypass reads, 246 permille miss on an 8-slot cache); and `make -f
   mk/firmware.mk firmware-measure` opened 200,000 tracks (30.21 MiB index,
   `sizeof(den_library_bridge)` = 551,376 bytes with 64 cache slots;
   galloping `run_end` + sequential format tally in `den_model_library`,
   binary-searched `ORDER_PATH` spoken scan in `den_library_bridge`) in
   **4 ms (4,290 µs)** with **12,195 reader calls (49,943,256 bytes; down from
   442,500 calls / 1,812,472,536 bytes at 87 ms prior to optimization)** and
   browsed 135 UI passes in worst 2,867 µs / average 139 µs with zero watchdog
   slips; real ATA disk timing still waits for a device run (§14.7).

   **Owner decision (2026-12-14):** closed at **200,000 items** as the design's
   target object ceiling across 1 TB and 4 TB media.
2. **What the device may never ask of a person** (§3.7) was left open. Proposal:
   never format, never erase, never "repair", never open a terminal, never
   install a driver. Settled by approval or replacement of that list.

   **Owner decision (2026-12-14):** approved the five-item list verbatim; closed.
3. **Battery behaviour under 10%** was deferred to the interfaces. §8 has since
   answered it — the room blinks red and the device powers off after five seconds
   — so this row is waiting only for the owner to say it is closed (§14.4).

   **Owner decision (2026-12-14):** closed per §8.

### 3.10 The named exceptions

The refusal of the network is not a ban, it is a list. Every use has to be on
it, and nothing joins it without being written down here — which is why this
section grew when §7 was written, and why it will have to be amended again if it
grows further. The device's half is enforced by hardware rather than by
discipline: it has no radio (§1), so nothing granted here can leak into it.

**Granted.** The companion may reach the network for these purposes and no
others:

1. **Podcast episodes** from a feed the person added, including looking at a feed
   on its own to see whether anything new exists.
2. **Audiobook files** the person chose.
3. **Listening history** to a service the person connected (§2.6).
4. **Cover art and editorial text** for the library (§7.5).
5. **An update check** at startup (§7.8).
6. **Lyrics** for a track, from LRCLIB, only when the person has switched lyrics
   lookup on and asked for that track.

Each one fetches something the person already owns or already asked for. None of
them reports how the device is used. Lyrics lookup is off by default, requires
no account, never fetches in the background, and sends only the track's title,
artist, album and duration to answer the request.

**Not granted**, and these are the parts that matter:

- No account, no login, no identifier. A podcast is a URL and nothing more.
- No telemetry, no crash reporting, no analytics. Usage reporting only through
  the connected service above, only once the person switched it on, and only
  listening history: no device identifiers, no file names, no library contents,
  no diagnostics.
- No account with us. A connected service keeps its own account; we hold no
  identity.
- No cloud library, and no syncing a library between computers.
- No silent fetching. Nothing is downloaded that the person did not start.
- No badge, no notification, no "3 new episodes" on the device screen. The
  device shows what is on it.
- No store, no catalogue, no recommendation, no "people also listened to".

**Looking is not interrupting.** The companion may look at a feed whenever it
likes; it does not get to spend the person's attention on what it found. New
episodes wait in the podcast list until the person is there, and the device
never shows a count, a badge or a notification. Looking and downloading also
stay different acts: nothing is fetched until the person says so.

**Audiobooks are the person's own business.** Where an audiobook comes from is
not the product's concern; whether the device can play it, is. Files it can read
sync. Files it cannot are marked in yellow-orange at selection with the
conversion offer of §3.5, and what happens after that is the person's decision.
*The price of that position:* there is no promise that a purchased audiobook
will play. Where a file is protected, the honest answer on screen is that this
file cannot be played — and the product acquires, unlocks and circumvents
nothing.

The device's silence is the point. A podcast is a subscription, and a
subscription is precisely the shape of thing that turns a resting place into a
feed. **The exception buys episodes, not attention.**

**Status: `SETTLED`** — closed by the owner on 2026-12-14 per §14.4: the audience,
the 200,000-object measure, the four journeys, the device's never-ask list,
the <10% battery rule (§8), and the named network exceptions are all decided.


## 4. The device experience

### 4.1 The shape: a vertical list

The root is a single vertical list, read top to bottom:

```text
Albums
Artists
Playlists
Podcasts
Audiobooks
Sleep timer
Extra's
Settings
```

This is a first version, not a doctrine. Richer roots — a wall of tiles, a
shelf of covers — will be designed later, and adding one must not disturb the
journeys in §3.

Two rows' placement deserves its reason in writing. **Sleep timer** lives here
and not on the playing screen, because it is a decision about time rather than
about sound — and while it runs, the row shows the chosen option and the preview
marks it active, so a timer is never invisible. The options are Off, 10 through
120 minutes in ten-minute steps, and End of album. Legacy 15 and 45 minute
settings map to 10 and 40 respectively. In all cases, the chosen option is persisted, and the
companion's sleep-timer field (settings.bin byte 32) imports into the same timer.
It keeps its row for that reason: the function exists nowhere else, the playback
bridge keeps no second countdown or fade, and an active timer must never become
invisible.

**Interface proposal for owner review.** The home preview follows the selected
section. The renderer borrows the current library window, with a monogram
for artists, a mosaic for playlists and a single cached cover for the other
collections. Extra's cycles through game and music symbols. Settings previews
its groups. Sleep timer keeps its interactive choices. The preview waits
2.8 seconds while lit. The next tile slides in as the previous tile leaves
over 384 ms (targets in den_app.c and den_ui_frame.h).
The lower pane shows the current title, artist, playback state and progress.
No track leaves a quiet text label, without a substitute cover.

**Extra's** keeps the five games one press from its list. Below the rule,
Sonic DNA reads the eight bands and tempo of the validated DNS1 profile,
or explains when no profile is available. Musical Journey shows the five
latest track titles published during this session. It does not import the
Mac's listening history. Simulator screen ID 18 remains the same.

**Games** are in that list (§4.3). In 2048, Menu, Next, Play and Previous move
up, right, down and left on the press edge. Centre opens options during play.
Sudoku uses the wheel and Centre to move and edit, Menu to cancel or go back,
and Play for options. The games consume these keys before playback controls.
Holding Centre opens the same options in all five games. Resume returns to
play. Restart repeats the opening deal, puzzle or music round. New game
deals again, advances the puzzle or draws a fresh sample. Both actions need
confirmation. Chess uses the standard opening for both. Back to Extra's
leaves the saved position intact. Settings survive either action.
Device setting 17 stores separate switches for motion in 2048 and Sudoku,
accent tiles in 2048 and conflict marks in Sudoku. The input loop advances
ten 16 ms steps for tile travel or cursor feedback, skipping elapsed frames.

The state log stores settled positions under type 7. Keys 1 and 2 hold the
2048 board, score, best and generator state, and the Sudoku puzzle and entries.
The 36-byte 2048 record adds an opening seed. Older 32-byte saves resume
normally and use their saved generator state for the first restart.
Key 3 holds the chess position, last move, cursor, opponent and move hints.
Keys 4 and 5 keep the two music rounds by content hash, including order,
score and revealed answers. If a track is gone, the game deals again.
Game history shows the active round and up to five earlier rounds per game.
Only confirming Restart or New game archives the outgoing round. Type 7,
key 6 starts with 150 bytes in game order, newest first in each group. Each six-byte
entry holds the action (0 empty, 1 new game, 2 restart), result and a
little-endian score or puzzle number. Chess uses the result alone.
The original 150-byte record remains readable. New records append 225 bytes
(five games × five archives × three actions × three bytes). Each action holds
origin plus one, destination and value. Zero origin means unavailable. The
selected archive shows its available moves in order. Up and Down select
a round. Chess also accepts Previous and Next. Opening a different round
starts its replay at the first saved action. Older records with no actions
stay still. A slide
records one travelling tile, a quiz records the selected answer, and a Sudoku
edit records the cell and digit. In-progress actions are session-local until
archived. The reboot case in test_app.c checks the archive and active save.

Chess uses Menu, Next, Play and Previous for one square up, right, down
and left respectively. Movement stops at the board edge. Turning the wheel
leaves the cursor in place. Centre selects a piece, deselects it on its own
square or confirms a move. The direction buttons cycle promotion choices.
Hold Centre for options. Previous and Next browse the choices, including
Back to Extra's and the two-player, Easy and Normal opponent modes.
The computer examines one origin per pass. Castling, en passant, promotion,
mate and stalemate are supported. The game draws after 100 quiet half-moves
or with bare kings and at most one minor piece. Repetition is not tracked.

The music games take two to four distinct songs, excluding spoken items.
The bridge reads one candidate per pass, up to 256 per deal. Needle Drop
borrows the decoder for the opening five seconds. Next replays the clip.
Leaving reopens the queued track at its saved position and play state.
Music Timeline accepts any earliest remaining year, including ties, and
reveals the year after each answer. Play opens options in either game.

Extra's took the eighth-row menu's former Recently
added shortcut. The index has no reliable addition dates. Its unused view and
synthetic ordering have been removed. Simulator screen ID 11 stays reserved.

### 4.2 The depth rule

**No path in the product is deeper than four screens.** The deepest is:

```text
root → Artists → artist (their albums) → album (tracks)
```

That is one screen less than Apple's equivalent, and the reason is that there is
no "Music" wrapper between the root and the library — leaving it out is exactly
what pays for the artist level. Nothing may add a fifth.

### 4.3 The screens

| Screen | Reached from | Holds |
|---|---|---|
| Root | hold Menu | the eight rows above |
| Albums | root | every album, sorted by artist and release year |
| Album | Albums, Artist | its tracks |
| Artists | root | every artist, by display name |
| Artist | Artists | that artist's albums, and "more of this artist" |
| Playlists | root | the playlists |
| Podcasts | root | the subscriptions |
| Podcast | Podcasts | its episodes, newest first |
| Audiobooks | root | the books |
| Audiobook | Audiobooks | its chapters |
| Extra's | root | five games, Sonic DNA and Musical Journey |
| 2048 | Extra's | four direction buttons move tiles, Centre opens options |
| Sudoku | Extra's | fixed givens and editable cells |
| Needle Drop | Extra's | identify a clip from the library |
| Chess | Extra's | local play or an iPod opponent |
| Music Timeline | Extra's | choose songs in release order |
| Settings | root | §4.7 |
| Equalizer | Settings | the bands |
| Now playing | anywhere | §4.4 |
| Queue | the now playing stack | what plays next, editable |
| Charging | cable in | the room, battery, what plays (§3.6) |
| Sync | cable in, companion | the room, progress (§3.5) |
| Error | a failure | the room, the code, whether the music is safe (§3.7) |

Album tiles show just the title. The 68 px slot centres the outside ink
columns, including the three dots for overflow. After 1.2 s on one selection,
the full title moves one pixel per 50 ms step and holds its last position for
one second before returning to the abbreviated label. These are design
intervals in den_ui_albums_tick. Selection changes, leaving Albums and a
dark display reset the motion. Artist, playlist and spoken tiles keep two
centred lines. Album, artist and playlist detail share a larger heading,
a secondary line and aligned list text.

### 4.4 Now playing

Full has two layouts. Beside cover (01, the default) centres one or two
title lines beside a 120 px square. Artist and album share the accent line
above. Beside scales the existing 112 px source one scan line at a time.
Sleeve (06) centres the native 112 px square in a 156 px column with 22 px
above it. Album and artist sit below. Six overlapping regions in two rows
of three each sample 15 × 15 pixels. Each contributes an actual cover pixel
from its most frequent RGB333 group. The field blends these colours with
a gentle brightness variation. The lower centre sample guides the label
colour and background. A 4 × 4 dither softens RGB565 banding. Missing art
retains the original placeholder and navy field.
The staged simulator follows sync’s artwork order from embedded art to
folder art and finally the Companion cache. The right column holds the
playback state, track number, title, format and progress.
The optional format line shows the decoder’s sample rate and source bit
depth when known, or the indexed bitrate for compressed audio.

Either layout takes any of three progress styles. Studio (default) uses a
white capsule with an accent mark, Playhead a narrow vertical marker and
Waveform the relative RMS levels from Sonic DNA (§9.10). Beside uses
74 intervals. Sleeve pools them into 35 columns by maximum. Without a
valid profile, Waveform accumulates peaks from the PCM consumed during
playback. Unknown and skipped intervals stay at the baseline. All three follow the playback clock. A tick repaints
only the progress band. The other views keep their existing layouts.

What it holds: cover art, title, artist, album, track n of m, elapsed or
remaining time, the progress bar, shuffle and repeat state, and the format and
bitrate readout — which can be switched off in Settings.

What it does not hold: battery and a preview of the next track. The charging
screen owns the battery, and the header battery icon is suppressed on Now
Playing (all four views), Error and Sync; list and header screens may show it
when the Battery icon setting says so. The screen is not allowed to fill up;
that constraint came with the section and it is what keeps the rest of this list
honest.

**The queue owns which track is playing and "track n of m" (§4.5); this screen
owns only the position within it, the elapsed clock and the person's shuffle and
repeat.** One owner for the playing row, so the screen cannot disagree with
itself.

**The stack.** Now playing is not one screen but a horizontal stack, cycled with
the centre button, because a wheel has no "one step to the right":

```text
now playing → cover, title, artist only → lyrics and vinyl → queue → now playing
```

The full player keeps the progress area clear. After the first Centre press
the header names Player, Minimal, Vinyl and Queue, underlining the current
view. Centre advances through the views. Menu returns to Player. On a
populated Queue, Centre plays the selected track or drops a carried row.
The count beside Up next excludes the current track.

Four views, which is the limit §4.2 sets. The lyrics and the turning-record
animation share one view: the record on the left, the words on the right. They
were two views until the queue needed a place, and merging them was cheaper than
giving up either.

**Lyrics and their caps.** The words arrive as a timed sidecar beside the track.
The device keeps at most 96 timed lines, 96 bytes per line including the NUL,
through an 8 KiB scratch buffer (`den_library_bridge.h`); the companion's
`DenPodLyrics` normalises to those same numbers and reports what it had to drop.
An online lookup is opt-in, off by default, and only runs when the person asks
for it (§3.10).

The wheel is volume here, and the volume indicator appears and fades after about
a second and a half.

### 4.5 The queue

Its own view inside the now playing stack rather than a panel over it, and
editable: items can be **removed and reordered** (§6.5). Nothing is added from
the queue — adding happens in the lists, where the choice was made.

### 4.6 Buttons and wheel

| | In a list | In now playing | In lyrics |
|---|---|---|---|
| Menu | back one level | leave now playing | back to now playing |
| Menu, held | root | root | root |
| Centre | open | next view in the stack | next view |
| Play/Pause | play or pause without leaving | pause | pause |
| Prev / Next | previous or next track | previous or next track | previous or next track |
| Prev / Next, held | scrub, accelerating | scrub, accelerating | scrub, accelerating |

At the root, Menu does nothing at all — no wiggle, no sound. *(That last rule and
the "hold Menu" row above are assumed rather than said out loud; they are
written here so they can be contradicted.)*

The wheel: scrolls in every list; opens the letter ladder once the scroll passes
a speed threshold, with the letter shown large; adjusts volume in now playing;
scrolls the text in lyrics; adjusts the value in the equalizer and in every
Settings row that has one.

### 4.7 Settings

The visible groups are Audio (Equalizer, Volume limit, ReplayGain, Smart
shuffling and Repeat), Customisation (Album view, Format & bitrate, Accent
colour, Now Playing and Progress bar), System information (About, charge
percentage and power source) and Other Settings (Backlight timeout,
Brightness and Battery icon). Menu returns to the selected group. Five
horizontal equalizer sliders follow the Companion layout, with signed dB
values at the right. The original preference indices below stay stable.

1. Album view — how the album axis is drawn: covers or list.
2. Format & bitrate — the now-playing readout, on or off.
3. Equalizer.
4. Smart shuffling — on or off.
5. Backlight timeout.
6. Volume limit.
7. About and version.
8. Accent colour — one of the five in §5.6.
9. Repeat — Off, All or One.
10. ReplayGain — Off, Track or Album (§11.12).
11. Brightness.
12. Battery icon — When charging or Always. It applies to list and header
    screens; Now Playing, Error and Sync never draw it (§4.4).
13. Now Playing — Beside cover or Sleeve.
14. Progress bar — Studio, Playhead or Waveform.

The firmware packs layout in bit 0 and style in bits 1–2 of setting 18.
The companion writes the same choices separately to settings.bin bytes 34
and 35 and to the playerLayout and progressStyle JSON fields. Legacy zero
bytes and missing JSON keys select Beside cover and Studio. The binary
reader rejects unknown values before applying any field.

**Smart shuffling** (row 4) is an ordering, not a mood. At each position of
the run, in this order: first, de-clumping — an entry sharing its predecessor's
album or artist is placed only when every entry still remaining shares one of
those with the predecessor; second, among entries equal on that, one just heard
(§2.7's history) is placed only when every remaining entry was just heard;
third, among entries equal on both, the largest still-remaining album group
comes first, then the largest artist group; last, random chooses among equals.
The first rule is a per-position promise, stated exactly: a same-album or
same-artist adjacency appears only when, at that position, no remaining entry
avoided it. It is not a promise that a cleverer whole-run order could never do
better across both attributes at once. The evidence so far is host and sim
only; what the ordering costs on a device, against §11.13's 33 ms rule, is
still owed (§14.7).

Scrobbling is **not** here: that switch belongs in the companion (§7).

### 4.8 Covers

The album axis can be drawn as a list or as covers, switched in Settings. It is
not called Cover Flow; that is Apple's name for Apple's thing.

### 4.9 Sorting and grouping

- **Albums** by artist, then by release year.
- **Multi-disc albums** are one album, not one per disc.
- **Compilations** go under Various Artists when they genuinely are various
  artists; otherwise under the artist or band on the cover.
- **Leading articles are ignored for sorting**, so *The Beatles* sits under B,
  and the same goes for *A* and *An*.
- **Artists** are sorted by their display name, not by surname. One rule, no
  per-artist exceptions.

### 4.10 What is absent

There is no inventory of missing features, and that is deliberate: an inventory
goes stale the day something is added, and then it starts lying.

The test is §2.6 — **anything that serves listening is welcome, anything that
competes with listening is not.** Two things are absent by physics rather than
policy: radio and Bluetooth, because the hardware is not there to test (§1).
Video and photos are not in the first version.

### 4.11 What this section hands to the rest

- **§5, eight rows and no title bar.** The root has eight rows on a 240-pixel
  screen, so the row height is §5's problem. So is the fact that this section
  leaves no room for a title bar: the screen has to say where you are without
  one.
- **§6, the button matrix above** and the centre cycle of §4.4, including the
  rule that Menu at the root does nothing.
- **§7, the scrobbling switch** lives in the companion and nowhere else.
- **§9, the album axis at 250,000 objects** — the letter ladder of §4.6 is the
  only fast path in the first version, and it has to hold at that size.

**Status: `SETTLED`**

**What it costs.** A vertical-list root is one level deeper than a library-first
root would have been, and eight rows of it fit a 240-pixel screen only just.
Refusing a search row means the letter ladder carries the whole library. And
refusing to keep an inventory of absent features means some questions are
answered by argument every time instead of by lookup.

**What it forbids.** No path deeper than four screens. No fifth view in the now
playing stack without removing one. No title bar. No setting on the device that
belongs in the companion. No invented inventory of what is missing.


## 5. Visual design

### 5.1 The principle: a museum, not a dashboard

Roon's own account of its 2020 redesign is the reference, and it is worth
quoting because it is the whole idea in two sentences:

> "…takes its inspiration from the idea of the museum — an airy, neutral
> environment in which to display things of beauty. We also took cues from
> classic music magazines, using bold typography and innovative layout…"

Translated to a 320×240 screen: **a quiet ground, a strict grid, and one object
at a time.** The ground never decorates. No cards, no panels, no rounded
corners, no shadows, no gradients — with exactly one exception, the room. What
differs from the ground is the object: a cover, a name, a line of text.

The room in §3 already obeyed this without being told: a small object in a large
empty space *is* the museum. That is why the ambient screens and the lists feel
like the same building rather than two designs sharing a device.

### 5.2 Two families, one division of labour

**Serif for the music.** Album titles, artist names, track titles, the album or
artist being displayed. **Sans for the machine.** Times, counts, lengths,
settings, labels, everything that is information rather than a name.

That split is Roon's — Grifo for headlines, Noto Sans and Lato for information —
and it is most of the reason their interface reads as rich instead of busy.

**The serif is Playfair** — the 2023 variable family, not the older *Playfair
Display* — under SIL OFL.

It was chosen against Grifo, and the reasoning is worth keeping because it will
be questioned again. Grifo (R-Typography, Rui Abreu, 2016) is the face Roon uses
and the face this section was designed around: extreme stroke contrast,
bracketed serifs and sharp triangular terminals that Abreu calls *talons*. But it
is commercial, and so are the typefaces that genuinely resemble it — Noe Display,
Eksell Display, Bely Display. The choice was therefore never *pay or match*; it
was *pay for Grifo or approximate it*. Playfair approximates it closely: high
contrast, sharp wedge serifs, economical. And it won on one structural point —
it is variable with an **optical-size axis**, which does the work Grifo does with
three separate cuts.

Two consequences, both of which will be got wrong by default:

1. **Use the axis; never one instance everywhere.** Instance the optical size low
   for the 17-pixel names and the 12-pixel body, and high for the 34-pixel
   display. At a low optical size Playfair's hairlines are thickened on purpose;
   at a high one they are thin. One instance everywhere reproduces exactly the
   failure that Grifo's three cuts exist to prevent, and then blames the panel.
2. **Nothing is gated on a purchase.** OFL is compatible with distribution under
   GPL-2.0-or-later, so no licence stands between the build and a release. The
   instances are baked into the atlas at fixed optical sizes and weights, because
   the renderer on this device will never do variable-font interpolation.

The weights are deliberately few: **one regular instance** for the 12- and
17-pixel sizes, **one semibold instance** for the 23-pixel track title,
and **one black instance** for the 34-pixel display size.

The sans stays **IBM Plex Sans**, which the previous tree already licenses, and
whose atlas generator already exists.

**The sans is under question, and the measurement says why it cannot simply go.**
The owner asked on 2026-11-28 for it to be removed, because at this size it
reads as a computer interface rather than as print. Playfair does not survive
the sizes the sans covers: at 12 px its hairline is 0.40 px and 19 % of its thin
strokes reach 90 % ink, and at 11 px it is worse. The serif holds at 17 px —
0.52 px hairline and every stem at full ink — which is why a list that needs no
small text, such as §4.1's root, is already set in one family. Whether the
places that still want an eleven-pixel line are deleted, enlarged or given a
text serif is open, and the answer is the owner's.

**Grifo's trial files must not be used.** The R-Typography test set circulates
under three family names — *Grifo Teste*, *Grifito Test*, *Grifinito Test* — one
per width, each in S/M/L. Its name table carries the string *"For testing
purposes only. Commercial use requires licensing from r-typography.com."*, and
its character set is **65 code points**: letters in both cases, ten digits, a
space, a comma and a full stop. No accents, no apostrophe, no ampersand, no
slash — it cannot set *AC/DC*, *Guns N' Roses* or *Björk*, and it may not be
redistributed. Recorded here so that nobody later finds the folder and mistakes
it for the project's typeface.

### 5.3 The room

Isometric, open at the top so that the music bubbles of §3.5 can rise out of it,
with a doorway. One drawing, four states, and each state is the same drawing in
a different colour:

| State | Cycle | Colour |
|---|---|---|
| Empty | red → white → red | `#C63A2E` |
| Error | blue → white → blue | `#2E6FC6` |
| Syncing | fill rises | `#3E8E4E` |
| Charging | fill rises | `#3E8E4E` |

**Only the room animates; the space around it is static.** A 4-second cycle over
roughly 4,800 pixels is nothing; an animated full screen is hundreds of times
more expensive, and §3.2 says that difference is paid in listening time.

**The fade must be dithered.** RGB565 has 32 levels of red, so a smooth fade
across a large area bands visibly. An ordered Bayer 4×4 dither over the fading
region is a few hundred lines and the difference between a gradient and a
staircase.

### 5.4 The grid and the numbers

| Token | Value |
|---|---|
| Base grid | 4 px |
| Margin | 12 px, column 296 px |
| Row | 26 px |
| Type scale | 34 display · 23 track · 17 name · 14 information · 11 meta |
| Body text | 12 px serif, 16 px leading (reserved, see §5.7) |
| Selection | the row, marked: accent title and a 3 px accent bar at the screen edge |
| Hairlines | 1 px, under a list block only — never between rows |
| Motion | Elapsed time and integer smoothstep, with the bounds below |

The owner's motion selection uses one clock sampled before drawing. The
durations in den_ui_frame.h are design targets. A switch takes 144 ms, selection
and wheel feedback 120 ms, a page, chess move or EQ change 224 ms,
album travel and Queue reordering 360 ms, and game entry, Home preview or
track feedback 384 ms. The album lift starts at 1.2 s, including on short titles. The
selection changes immediately. Animation can skip samples. A dark panel
discards temporary state. Only the initial Home wordmark reveals on startup.

The selected cover follows a shallow arc as the grid gives way to the
album and its rows. Back reverses the path from the last drawn position.
The Home marker stretches towards the next row. The ladder letter grows
about its centre using interpolated glyph coverage. A rapid Sleeve change
starts from the last displayed swatches. Visible queue rows follow their
own labels on shuffle and cancellation. Rows entering the window fade in.
A promoting pawn reaches the far rank before the new piece appears. A game symbol opens into
the board from the centre. The carried Queue item draws over displaced rows.
Sync sends a miniature sleeve from computer to player. Active transitions
request another sample after 16 ms. The companion advances the simulator
by measured elapsed time capped at 80 ms per update. A full simulator
audio buffer pauses audio work while the interface continues to advance.

Selection and navigation have independent clocks. The list marker and
chess cursor start each move at the last presented position. A tile gains
four corners which close into the existing outline. The artist monogram
and playlist mosaic travel between grid and detail in both directions.
Spoken media keep their two columns. Their rows settle in sequence, as
do the settings groups, game options and listening journey. Sonic DNA
rises to the stored band values. On track changes the player uses the
content hash already sampled for clock redraws. Vinyl moves the arm on
entry and advances the highlight only while playing in that view.
The 128 angular positions at 16,384 µs per position are design values
in den_ui_now_playing.c. Idle artwork is not a playback clock.

The companion keeps view identity through section and inspector changes.
Selection, hover, cover loading, storage bars, drag targets and the sync
controls use short local transitions. The wheel reflection follows the
pointer without interpolating the angle across its seam. The new SwiftUI
effects honour Reduce Motion. The simulator panel uses firmware frames.

Home previews and the idle player use the firmware clock. Sounding markers
belong to Albums, Artists, Podcasts and Audiobooks only. The Sleeve blend
retains six colour samples, never a borrowed previous cover. Waveform pulses
scale with local track data. Lyrics interpolate between successive line times
and use the known track end for the final line. This supplies no word timings.
The cover settles at natural exhaustion of an unrepeated music queue with
album metadata. Carry and shuffle pair visible queue occurrences one to one.
The transfer illustration on Sync uses a symbolic cover. The battery sweep
leaves the numerical charge unchanged. The sleep preview follows the remaining
timed interval. The router wraparound and reversal test and the album hover
test exercise synthetic times. Gallery captures wait for finite transitions
before comparing stable endpoints where possible.

Eight rows at 26 px fill 208 of 240 pixels, which leaves 32 for the margins and
the eyebrow that replaces the title bar §4 forbade.

**The selection is a mark, not a block.** The owner chose it on 2026-11-28: the
selected row's title takes the accent and a three-pixel accent bar sits at the
screen's left edge, outside the 12-pixel margin. Both alternatives were drawn
and refused — an ink block is a black band across an otherwise airy page, and an
accent block puts the 11-pixel meta line on a field that measures 4.2:1. The
mark is also the shape Roon gives the current row in its own sidebar, which is
where it came from.

**No scrollbar.** Position is shown by the partially visible row at the edge of
the screen — a row cut in half means there is more in that direction. That is a
scroll indicator without a single pixel of chrome.

### 5.5 Three densities, as a setting

The density is not a design decision, it is a setting, which is what §4's "we
will see how it works out" actually needed:

| Density | Row | Art | Rows shown |
|---|---|---|---|
| Compact | 26 px | none | 8 |
| Standard | 34 px | 24×24 cover | 6 |
| Covers | — | 92×92 grid, 3×2 | 6 |

Compact is the default, because it is the one that survives a library of a few
hundred thousand items. Covers is the one that looks like the product in a
photograph, and is one press away.

### 5.6 Colour

The palette is a set of roles, not a set of hex values, so that the values can be
replaced without touching anything but one table:

| Role | Proposed | Why |
|---|---|---|
| Ground | `#FFFFFF` | white; the panel shows it as (255, 255, 255) |
| Ink | `#14120E` | 18.7:1 against the ground, survives daylight |
| Muted | `#6E6559` | 5.7:1 — meta text only, never a name |
| Hairline | `#DAD2C2` | visible, never a line you notice |
| Accent | `#B4552A` | one per screen at most; the default of five |

**The ground is the owner's, chosen on 2026-11-28 after two attempts.** `#F2EDE3`
read as beige rather than as white. A warm white, `#FCFAF6`, was then tried and
refused too: it was still not white enough. A 5-6-5 panel can make only a few
near-whites, and what the candidates become on it is the whole argument:

| Source | On the panel | Reads as |
|---|---|---|
| `#F2EDE3` | (239, 239, 231) | beige — refused |
| `#F8F6F2` | (247, 247, 239) | warm, still off-white — refused |
| `#F7F7F7` | (247, 247, 247) | grey-white — refused |
| `#FCFAF6` | (255, 251, 247) | warm white — refused as not white enough |
| `#FFFFFF` | (255, 255, 255) | white — chosen |

Pure white is the panel's last step, and it is neutral rather than cold, so it is
not the hospital white the owner refused; the remaining warmth is in the hairline
and the muted line, not in the ground. It also lifts the selected title — accent
on ground — from 4.25:1 to 4.91:1, which is the first time that 17-pixel line
clears 4.5:1; the beige was failing it quietly.

**The accent is a set, because it is a setting.** The owner asked on
2026-11-28 that every accent already drawn stay available and become
user-configurable. The five values live in one table in `den_ui_frame.c`:

| Accent | Value | Note |
|---|---|---|
| Terracotta | `#B4552A` | the default, and §5.6's original |
| Blue | `#2E6FC6` | §5.3's error room; 4.9:1 |
| Green | `#3E8E4E` | §5.3's syncing room; 3.9:1, below 4.5 for the title |
| Red | `#C63A2E` | §5.3's empty room |
| Indigo | `#4A41FF` | cool, and not a room colour |

Three of the five are the room's status colours, so choosing one gives the
selection the same meaning as an error, a sync or an empty library. They stay
selectable because the owner asked for every accent to stay, and they are
recorded here as the ones to expect a question about. The setting has its row:
**Accent colour, the eighth of §4.7's fourteen rows**, after the owner expanded
the first version's seven-row list on 2026-12-14.

Two rules that are decisions rather than values:

- **The accent appears once per screen at most** — the selection, or the progress
  hairline, never both in the same view.
- **Album art is the only saturated colour on the screen.** If the interface
  starts competing with the artwork, the interface is wrong.

### 5.7 Editorial text: reserved now, filled later

Roon's real richness is text — credits, release data, a biography. The device has
no network, but the companion does, and can write that text into the library
during a sync.

So the **design makes room for it in the first version and leaves it empty**: a
12-pixel serif body style with 16-pixel leading, and a defined place for it on
the artist and album screens, clamped so that a long text can never push the
music off the screen. The text itself arrives in a later version without
redesigning anything.

**The 12-pixel body does not survive the panel.** Measured at 1× on 5-6-5:
Playfair's hairline at 12 px is 0.40 px and only 19 % of its thin strokes reach
90 % ink; the same setting at 15 px reaches 0.54 px and 78 %. So the reserved
style is one size short of usable, and choosing between 15 px and the sans at 12
is a visual decision that belongs to the owner (§14.4). Nothing depends on it
yet — the text it would hold is not written.

### 5.8 What this section hands to the rest

- **§6, the row is 26 pixels and the selection is the whole row.** The wheel must
  move in units the eye can follow, and the letter ladder of §4.6 needs a 34-pixel
  display size, which is why the scale has one.
- **§7, the companion uses the same two families** and the same scale. Two
  products, one typography.
- **§14, the font atlas is a build artifact.** Two families, five sizes plus a
  display cut, 4-bit alpha, generated from licensed sources with hashes recorded.
  Nothing generated is committed.

**The sources, as built.** Playfair `33cfecbc…1db61` (Version 2.203) and IBM Plex
Sans `3b031aa4…fe2e3` (Version 3.201), both under SIL OFL 1.1. The six instances
are Playfair `opsz 32 / wght 900` at 34 px, `opsz 22 / wght 600` at 23,
`opsz 16 / wght 400` at 17, `opsz 12 /
wght 400` at 12, and Plex `wght 400` at 14 and `wght 450` at 11, all at `wdth 100`.
The character set is 189 code points — ASCII and Latin-1, because §5.2 has to set
*Björk* and *Guns N' Roses* and §9.9 hands the device UTF-8 — and it costs
**93,754 bytes** in the ARM object. The output of `make -f mk/ui.mk atlas`
attributes 80,122 bytes to coverage, 13,536 to glyph tables and 96 to the
six descriptors. The track cut adds 18,813 bytes of glyphs and coverage
to keep the title readable between the two metadata lines in §4.4.

**The weights are measured, not chosen by eye.** At 11 px Plex 400 leaves only
46 % of its stems at full ink on the 5-6-5 panel; 450 reaches 85 % for 14 % more
ink, which is why the meta line is not the same weight as the information line.
And the failure is stem phase, not the palette: 44 of the 105 colours in *ALBUMS*
survive quantisation, and the muted role keeps 17 red, 34 green and 17 blue steps
between itself and the ground. What breaks at 400 is a 1.00 px stem landing
between pixel rows, which is fixed in the atlas generator and not in the colour
table.

**The optical axis does its work at the ends.** Between `opsz` 12 and 21 the
hairline moves 0.06 px — 0.57, 0.52, 0.51 — so 16 is the named cut at or below
the 17-pixel size rather than a compromise. At 34 px the same axis carries the
hairline 0.92 → 0.79 → 0.57 → 0.43 across `opsz` 21/32/48/96, which is why the
display cut stops at 32: 0.79 px is 1.13 times the room's own 0.70 px stroke at
the lockup's scale (0.55 units × 1.273), and `opsz` 96 would put the type below
the drawing's line.

**Status: `SETTLED`**

**What it costs.** Playfair is an approximation, not the original: the talon
shapes and the exact contrast curve are gone, and a project that later decides
it wants Grifo will redo the atlas. Two families mean two atlases rather than
one. A neutral ground with no panels means the layout has to be carried by
typography and spacing alone, which is harder than drawing boxes. And reserving
space for text that does not exist yet costs screen area today.

**What it forbids.** No cards, panels, rounded corners, shadows or gradients —
except the room. No scrollbar. No second accent on a screen. No committing a
generated atlas, and no font whose licence does not permit redistribution inside
the binary — which rules out every trial and every rental set.
## 6. Interaction and input

### 6.1 One control, one meaning

The wheel is the only continuous control on the device, and it does exactly one
thing per context. Everything else is five buttons. There is no touch, no
gesture language, no chord, and no long-press that means something different
depending on how long you keep pressing it.

The input hardware is polled once per main-loop pass with no interrupt behind it
(§1.2), which is why the numbers in this section are requirements rather than
intentions.

### 6.2 The wheel

**Rows per tick grow with the speed of turning**, continuously and with a
ceiling — not in steps, and not without one. A slow turn moves a row at a time; a
fast turn moves several screens per second; nothing moves faster than that
ceiling, so a hard flick can never overshoot the item you were aiming at.

**A reversal resets the acceleration immediately.** Turning back is almost always
fine adjustment, and it should behave like one.

**Momentum: none.** The list stops when the wheel stops. A device that keeps
moving after you have stopped touching it feels like it is not listening.

**Small deltas are discarded, but the filter is set low.** A wheel that leaks a
tick while the device lies on a table will make the selection crawl, so the noise
floor exists — but a slow deliberate turn must never be eaten by it. When the two
conflict, favour the deliberate turn.

**Scrolling is per pixel, not per row.** The 120 ms rule in §5.4 governs screen
transitions; it has nothing to do with scrolling, which must be continuous or it
looks like a slideshow.

**The letter ladder** appears once the wheel covers more than six rows in under
400 milliseconds: one large letter in the right margin at the 34-pixel display
size, and nothing else. The list keeps moving underneath it — the ladder is an
indicator, not a mode. Release the wheel and you stay where you are, and turn
again finely. Only A–Z get anchors; anything starting with a digit sorts above
the A.

**Latency.** From a wheel tick to a changed pixel: 33 milliseconds, as a
requirement rather than an ambition.

### 6.3 What moves, and what is chosen

**The highlight moves with the rows**, and the list scrolls only when the
highlight reaches an edge. A highlight that stays centred while the list moves
under it reads as a settings picker, not a library.

No wrap at either end, no bounce, no sound, and nothing at all happens when you
keep turning past the last row. The half-cut row at the edge of the screen is
what says there is more (§5.4).

The difference the whole section turns on: **inversion means "this is chosen",
the accent means "this is being carried"** (§6.5). They never appear together.

### 6.4 The buttons

| | In a list | In now playing | In lyrics | In the queue |
|---|---|---|---|---|
| Menu | back one level | leave | back | leave |
| Menu, held | root | root | root | root |
| Centre | open | next view | next view | play from here |
| Centre, held | — | — | — | remove this row |
| Play/Pause | play the selection, or pause | pause | pause | pause |
| Play/Pause, held | now playing | — | — | pick up this row |
| Prev / Next | previous or next track | same | same | same |
| Prev/Next, held | scrub | scrub | scrub | scrub |

**Play/Pause in a list is never ambiguous.** If nothing is playing, it plays what
is selected; if something is already playing, it pauses or resumes. It does not
try to do both.

**Prev within the first three seconds** of a track returns to the previous track;
after three seconds it restarts the current one.

**No button repeats.** Holding Menu acts once, not continuously. Autorepeat is a
keyboard behaviour and it feels wrong under a thumb.

### 6.5 The queue, and moving things in it

**Holding Play/Pause in the queue picks up the highlighted row.** The wheel then
moves it — and only it — up or down; Centre drops it where it lands; Menu puts it
back where it came from. The gesture is available nowhere else, so the button
keeps one meaning per screen.

**While a row is carried it is drawn with the accent instead of the inversion.**
Because §5.6 allows one accent per screen, the progress hairline gives way for as
long as something is being carried and returns when it is dropped.

**The row that is playing cannot be picked up.** The gesture simply does not
begin there; nothing happens, and nothing explains itself.

**Removing is a separate act from carrying**, and the gesture is assumed rather
than decided: holding Centre removes the highlighted row. It is written down here
so it can be contradicted — the queue needs a way to remove a row and this is the
only button still free in that view.

### 6.6 Hold, dark, sleep

The hold switch blocks the wheel and every button, and the screen stays dark
while it is on. With hold off, a turn of the wheel wakes the screen without
moving the selection, which is §3.6 and worth restating: waking must never
change what was chosen.

The screen goes dark after 30 seconds; after 1.5 minutes of no interaction the
device sleeps deeply, and that sleep is invisible in both directions — no
animation, no delay, no logo on the way back (§3.3).

§4.1's sleep timer is a different act: Off, 10 to 120 minutes in tens, or End of
album. It is one timer in the root, persisted there and imported from the
companion's settings; the playback bridge keeps no second countdown and no fade.

The charging view is dismissed by any press and returns after 30 seconds of no
interaction.

### 6.7 Feedback

**No sound.** Not for scrolling, not for selection, not for the ends of a list.
It is recorded as a *maybe later* rather than a never, because a click can be a
deliberate product choice; it is not one now.

**No haptics**, because there is no motor to drive.

Every other piece of feedback is the pixel: the moving highlight, the inversion,
the accent of a carried row, the letter in the margin. That is the whole feedback
vocabulary, and it is deliberately small enough to learn in a minute.

### 6.8 What this section hands to the rest

- **§9, the queue is device state.** Its contents and its order have to survive a
  power cycle, which puts it beside the listening history of §2.7 in the small
  set of things the device writes by itself.
- **§14, three testable numbers:** 33 milliseconds from tick to pixel, six rows
  in 400 milliseconds for the ladder, and three seconds for the Prev rule. Each
  can fail a build.
- **§7, the same restraint.** No sound, no notification, no animation that exists
  to please rather than to inform.

**Status: `SETTLED`**

**What it costs.** A wheel with a ceiling and no momentum cannot be flung
through a library the way a touch screen can, so the letter ladder is the only
fast path and it has to carry a library of a few hundred thousand items. Carrying
a row costs the single accent the screen is allowed, so the progress line
disappears while it happens. And the acceleration curve can only be tuned by
feel, which means it will be revisited on the device and not in this document.

**What it forbids.** No momentum. No wrap and no bounce. No autorepeat. No
second meaning for any button on any screen. No touch gesture. And nothing in
the interface may take longer than 33 milliseconds to answer the wheel.
## 7. The companion

### 7.1 What it is for

The companion is not a settings app bolted onto a music player. It is the other
half of the product, and §3 already said so: the device and the app are one
product, and neither is finished while the other is an afterthought.

Everything that is a *decision* happens here — what music goes on, in what
quality, with which cover, which firmware runs. The device is where listening
happens, and it is deliberately unable to reconfigure itself.

### 7.2 Platform, stack and signing

On first launch the entire main window welcomes the listener with the vinyl
room and the choice to set up an iPod or explore. Narrow windows stack the
room above the introduction. Updates & Repair reopens the same flow.
The menu bar, keyboard shortcuts and window share sync availability, including
pending removals. Installation and repair exclude competing sync or eject actions.

**macOS only in the first version.** Windows would be a second project, and it is
recorded as a later one. The reason is not laziness: §8's repair path is
`diskutil` and `fsck_hfs`, which exist only on macOS.

**Native SwiftUI with Liquid Glass**, and the same two type families as the
device — Playfair for names, IBM Plex Sans for information (§5.2). Both are OFL,
so they can be bundled.

The two design languages meet cleanly because they divide the same way:
**Liquid Glass owns the chrome** — window background, sidebar, toolbar, and the
sync control — and **the museum rules of §5 own the content** — the library, the
rows, the type. Glass on chrome, never on a card. Two corrections follow from
that, and both are easy to get wrong:

- **The type ladder is the macOS one, not the device's.** The 34/17/14/11 scale
  in §5.4 is for a 320×240 screen at arm's length. On a display it would be
  absurdly small. The families stay; the sizes come from the platform's ladder.
- **No light weights, no uppercase letter-spaced micro-labels.** Both are device
  habits that read as a dashboard in a Mac app.

**Signing: ad-hoc only.** The owner will not pay for an Apple Developer Program,
so there is no Developer ID and no notarisation. Three consequences, and the
first is a gift:

1. **Homebrew installs clean.** Casks download with `curl`, and `curl` sets no
   quarantine flag, so the app launches without Gatekeeper's dialog. The cask is
   the recommended path, and it is in the first version by requirement.
2. **A downloaded DMG does not.** The person gets *"Apple could not verify…"* and
   needs right-click → Open, or System Settings → Privacy & Security → Open
   Anyway. That is one time per app, it must be written in the README, and it is
   the price of not paying.
3. **The app must still be ad-hoc signed** (`codesign -s -`), or it will not run
   on Apple silicon at all — and the privileged helper of §7.9 is the component
   least tolerant of a weak signature.

### 7.3 One truth, two machines

The device and the companion **are one library, not two that synchronise.**
There is no separate companion database that can drift, and no second place where
a track can exist. The app reads the device, computes what differs, and writes
the difference. If it loses every scrap of its own state it can rebuild it from
the device.

Which also means the app keeps no hoard: no shadow copy of the library, no
artwork cache that grows without bound, no log that is kept because logs are
kept. The rule cuts both ways — §9 holds the device to the same standard.

The companion does keep its own local state: preferences (density, the blanket
AAC 320 switch, metadata lookup, scrobbling, lyrics lookup, the update feed URL,
recent folders), podcast subscriptions (exportable and re-importable as OPML),
and a disposable cache of editorial text and cover art. None of it is a second
library: losing it costs a preference or a re-fetch, and the device remains the
truth for what is on it. Podcast subscriptions can refresh together, and an
unreachable feed leaves its saved subscription untouched; episodes can be
downloaded in bulk when the person asks, never in the background (§3.10).

### 7.4 What it refuses

- An account.
- Telemetry, crash reporting and analytics.
- A store, a catalogue, a recommendation, a "people also listened to".
- A second library, or a drag-and-drop path into the device that bypasses the
  app. **There is no way to put a file on this device except through the
  companion**, and that is deliberate: it is the only place where "can this be
  played" can be answered before the person is disappointed.
- Anything automatic that changes the device without a person pressing
  something.

### 7.5 Covers, tags, and the unsorted

**Cover art comes from the file's own metadata first**, and only for files that
have none does the app look it up in a metadata database. Nothing overwrites a
cover a person put there.

**Editorial text** — credits, release data, a biography — arrives the same way
and is the material §5.7 reserved room for on the device. It is fetched on
request, it is text about the music, and it is never a recommendation.

**Missing covers are fetched in batches.** Tracks with local art are skipped;
the rest are grouped by album so one lookup and one download serve every track
on it, and the result lands in the persistent cover cache under the same
deterministic album key the editorial pane uses. Metadata lookup is a companion
preference, off by default.

**Lyrics lookup follows the same rule.** It is off by default, only runs for a
track the person asked for after switching it on, and sends nothing beyond that
track's title, artist, album and duration (§3.10).

**Files with no metadata at all are not rejected.** They go into a single place
called **`Unknown//Unsorted`**, and that place sorts to the very end of every
list and every wall of covers on the device. Music with a bad label is still
music, and hiding it would be worse than sorting it last.

### 7.6 The connected state

A cable goes in. The app notices the device, shows the **same room** as the
device does — small, lighting up — and enters a connected mode. It then sums
everything pending into **one count in the bottom-left corner**, across music,
games, settings, podcasts and audiobooks. Nothing is written while that count
grows; the person is free to change their mind.

One press starts it, and then the same green fill appears twice: in the sync
control in the corner, and as the room slowly filling on the device.

The count is the point. It answers the only question worth asking before a large
transfer: *how much is waiting?* — without a wizard, a review screen or a
five-step confirmation.

Connected, the device's library is browsable and removable: a removal is an
explicit line in the same hash-verified sync plan (with its `.lrc` sidecar),
never a separate delete path. A storage breakdown shows what occupies the
device by kind, and safe eject runs the validated `diskutil eject` once writing
is finished. Playlists can be edited here — remove, reorder, rename — and
imported or exported as M3U/M3U8. Files and folders dropped on the companion are
staged through the same sync path, never copied straight onto the device
(§7.4); a menu bar extra keeps the connected state one click away.

### 7.7 The sync

Library imports, podcast downloads and artwork or lyrics fetches hold off
sync until their results are ready. The setup phase of sync also blocks new
imports and removals. Resume includes pending deletions and local edits.

**Incremental by default**, full only on request. What differs is computed from
a **content hash**, so a renamed file is not a new transfer.

**Everything is calculated before anything starts.** What will fit, what will be
reduced in quality, what the device already has, and what will be converted. If
it does not fit, the app says so before the transfer with a number — *"this is
14 GB too much"* — and never discovers it halfway through. The plan runs its
removals before the transfers, so the space the arithmetic counts is free on
the disk when a transfer spends it.

**Conversion happens during a sync only for files the device cannot play.**
Playable files go first; the queue is then topped up as conversions finish.
Conversion runs with bounded parallelism and stays lossless where it claims to
be: ALAC to ALAC may be downsampled (192 kHz to 44.1 kHz is allowed because it
must be), but it is never lossy. The app also offers a blanket *"convert
everything to AAC 320"* switch for people who want the space.

**Failures are patient.** A file that fails goes once to the back of the queue
and gets one last try. If it fails again the sync **finishes anyway**, and the
failures are listed at the end. One broken file never holds the library hostage.

**Interruption resumes.** The cable comes out mid-sync; reconnecting offers to
continue, above the sync control, without scolding and without starting over.

**A sync can be stopped.** Cancelling stops handing out work, terminates an
in-flight conversion, removes its temporary file and leaves an already-published
destination intact; abandoned lines are not reported as file failures.

**The transport is a mass-storage bridge over the music volume only**, and the Mac
does the writing with its own HFS+ implementation (§16.8). That is why the device
needs no HFS+ writer at all.

### 7.8 Updates: three flows, all in the first version

The Mac now withholds DFU for a zero bootloader version, missing proof
or a mismatched image. Release packaging uses only the public hardware
gate in §14.6. For separate DFU updates the Mac requires the matching
firmware to be reported first. The joint order below remains the design
target pending evidence for the transition from the previous firmware.
Raw repair refuses to overwrite a confirmed slot in either state copy.


All three exist in the first version, because §7.1's promise cuts the other way
too: if a later release ships a new bootloader, the app that installs it has to
already be on everyone's Mac.

**Firmware only.** The person plugs the device in; the app sees it, installs the
new image through the normal connected path, and sends the restart command.

**Bootloader only.** The person puts the device into DFU. The app quits Apple's
device processes, scans for the DFU device, flashes the bootloader, and stops
there — no forced restart, no firmware change.

**Both.** The same DFU step for the bootloader; the device then starts by itself,
the new firmware sees the cable and switches to the connected state, the app
installs the firmware, and sends the restart.

**The dangerous moment in the joint flow** is the one between the flash and the
firmware install, when a new bootloader runs an old firmware. It is why §10 has
to require that a bootloader always accepts the previous firmware version — and
why §8's refusal state exists at all: if the two disagree, the device goes to the
blue room and asks for the app, which is a state the person can recover from
instead of a brick.

An available update is shown **above the sync control in the bottom-left
corner**, from the startup check of §3.10.

### 7.9 The helper

The app may install a **privileged helper** that asks for permission, because
DFU flashing and `diskutil` repair both need rights the app does not have.

This is the most dangerous component in the product, and it is recorded as such:
a helper that runs as root on a Mac and can touch any disk is a larger risk than
anything on the device. It must therefore do a short, fixed list of commands,
take no arguments from the network, and be the part of the codebase that gets
read hardest.

### 7.10 What the device does without it

The device is fully usable without the app, and can run for years that way if
nothing goes wrong: it plays, browses, remembers, and keeps its own history.

What it cannot do without the app is change anything. Every setting, every sync,
every install, every update, and every error goes through the companion — and
there is no drag-and-drop back door, by design (§7.4).

### 7.11 What this section hands to the rest

- **§8, the repair path.** The app is the rescuer; the mechanism by which it
  reaches a device in the blue room belongs there.
- **§10, the bootloader must accept the previous firmware**, because §7.8's
  joint update flow depends on it.
- **§9, the unsorted bucket.** `Unknown//Unsorted` sorts last everywhere, which
  is a rule about the library's order, not about the app.
- **§13, the typefaces** are bundled under OFL in both products, with the licence
  text shipped.

**Status: `SETTLED`**

**What it costs.** macOS only means Windows owners wait for a later version. Ad-hoc
signing means the DMG path carries a Gatekeeper step that the brew path avoids.
A single library means the app cannot work while the device is absent. And the
privileged helper buys DFU and repair at the price of running as root on someone
else's Mac.

**What it forbids.** No second library, no shadow copy, no unbounded cache. No
account, telemetry, store or recommendation. No drag-and-drop route into the
device. No automatic change to the device that a person did not press. And no
network use outside the list in §3.10.
## 8. When it breaks

### 8.1 Three kinds of failure, and one that is not a failure

| Kind | Who sees it | What happens |
|---|---|---|
| **Refusal** | the bootloader | no verified image: missing, bad signature, manifest mismatch, boot state inconsistent, dirty journal, partition map unreadable |
| **Degraded** | the firmware | it runs, but the library index is unusable, the artwork cache is not readable, the history record is corrupt, the audio path failed |
| **Fatal** | nobody | the panel or the PMU does not answer. There is no screen to draw on, so nothing is drawn. |
| **Low battery** | the bootloader | not a failure at all — see §8.4 |

The distinction matters because it decides who may draw and what the person can
still do. A refusal leaves the bootloader in charge, so the only rescue is the
app. A degraded start leaves the firmware running, so the device can still be
used — narrowly (§8.9).

### 8.2 Who draws

**Both programs draw the same room**, with the same code, shared rather than
copied (§6's warning about two implementations applies here too).

But each one draws **only the failures it can actually see.** An unverifiable
image is a bootloader fact and the firmware will never know it happened. A
corrupt library index is a firmware fact and the bootloader has no opinion about
it. Duplicating the detection to make the code symmetrical would be inventing
knowledge, and inventing knowledge produces the wrong screen with confidence.

### 8.3 The screen

The room, fading blue to white and back, in the still space of §5.3. Beneath it
**one short code**, and beneath that **one plain sentence about whether the music
is intact** — because that is the only question a person actually has at that
moment (§3.7).

Nothing else. No stack trace, no list of causes, no advice beyond the one the
situation warrants. If the device needs the app, the screen says so in that same
sentence.

### 8.4 Low battery is not a failure

If the battery cannot carry a boot, the room **blinks red** and the device
switches itself off after five seconds. The space around the room stays still,
and nothing is said, because nothing is wrong: it needs a cable, not a
diagnosis.

This is deliberately different from §3.6's charging view, where the room fills
green. Blinking red means *not enough to start*; a green fill means *filling*.

### 8.5 The reason is recorded, not recited

Every failure writes a short record — what failed, which program noticed it, and
when — into the small append-only region that §2.7 already assigns to the
device's own state.

The screen shows one code because a person may want to quote it. The **app reads
the record directly**, so nobody has to retype anything, and the diagnosis the
app gives is based on what actually happened rather than on a code table looked
up by hand.

### 8.6 Service mode

When the device is in the room and a cable is connected, it exposes **the whole
disk** to the host as a mass-storage device, so a repair can look at the
partition map and the first stage as well as the data.

**It is read-only until the app asks for write access and the person confirms.**
A writable LUN that appears the moment a cable goes in is a loaded weapon. The
unlock sampler is nonblocking: it refuses `DATA_PROTECT` immediately until Centre
has been held continuously for a chosen 500 ms, then permits the existing unlock
request to be retried. The companion retries only that definitive refusal, with
short delays inside its existing 10-second confirmation window; ambiguous
transport failures are not retried as plain refusals. The 500 ms and the physical
hold/release behaviour are chosen bounds awaiting a device run, not measurements.

**Service mode exists only in the failure state.** It is not a daily disk mode,
it is not a way to copy music, and it never appears while the device is healthy
(§7.4 — nothing gets onto this device outside the app).

The cost is in §1.4: this is what pushes the bootloader near the top of its
126 KiB ceiling.

### 8.7 The repair

After eject, reconnecting the same serial allows a read-only audio and lyrics
scan. File hashes are compared against the last clean on-disk snapshot, when
one exists. An incomplete scan cannot establish missing files. A clean journal
alone says nothing about the contents of a track.

The guided view keeps the selected disk and progress visible. The controller
rechecks the target before repair. If a direct raw journal check is unavailable,
the fallback verification must succeed before the wizard can report success.

The app's sequence, in this order and no other:

1. **Claim the disk.** Unmount it, and take it away from anything macOS might do
   on its own — an automatic repair behind the app's back is the failure mode
   that makes people distrust repair tools.
2. **Take a raw image of the whole disk** and prove it can be read back.
3. **Run the repair** — `diskutil repairVolume`, which reaches `fsck_hfs`, which
   replays the journal.
4. **Show the outcome** in full, including anything moved to `lost+found`.
5. **Draw the conclusion**: what is intact, what was lost, and whether the device
   can be trusted again.

**Step 2 is mandatory** in the manual flow above — that single rule is what makes
a bad repair undone-able instead of permanent. **Owner decision (2026-12-13):** in
the companion's automatic Repair & Recovery Wizard, the person explicitly chooses
on the pre-start screen whether to create a verified raw backup first (*Yes* —
full verified `.img` copy before repairing — or *No* — skip whole-disk imaging and
run claim, read-only journal check, Service Mode Centre-hold unlock when needed,
journal repair/verification, and safe eject automatically). Choosing *No* means no
raw rollback image; repair still never formats or erases.

Repairing is allowed. Erasing is not — with one exception, below.

### 8.8 The one format

First Install checks the bundled images against the release manifest before
claiming the disk. Changing targets resets consent. Bootstrap writes require
the expected volume to be mounted on the selected disk. Retry in the same
session retains completed partition, bootstrap and verified firmware steps.
A failed eject can be retried without writing firmware again. For automatic
targets with a USB serial, the Mac remembers one completed step for up to
24 hours (a conservative recovery bound). Resume requires an explicit action
and matching release digests. Disk writes require a matching serial. Resuming
at firmware also checks the mounted volume, board marker and index. No consent
to partition is stored. An absent serial or an ambiguous write never triggers
automatic formatting. Discovery alone may retry six times at half-second
intervals. These limits are implementation bounds, pending a device run.

There is exactly one place in the product where the app may format or erase, and
it is **the first installation, to prepare a device that has never been set up.**

Because that is the most destructive action in the product, it is gated the way
destructive actions deserve:

- it is reachable only from the first-install flow, never from the main window;
- the device must report itself as empty or explicitly repurposed;
- a verified raw image of the whole disk is always taken first, with no exception
  (independent of §8.7's optional backup choice in repair);
- the person **types the device's name** to confirm — a checkbox is not enough
  for something that cannot be undone;
- and it is impossible while any music is present unless the person both ticks
  that they understand the loss and types the name.

If any of those gates cannot be met, the action does not exist. **This is the
single riskiest thing the product can do to someone's data, and it is the one
place where being annoying is correct.**

**Owner decision (2026-12-14):** in the companion's animated First Install
wizard (opened automatically on first launch and reachable afterwards from Updates
& Repair), the person explicitly chooses either *Create verified raw backup*
(streaming `.img` + SHA-256 verification before formatting) or *Continue without
backup* (passing `--no-backup` alongside an explicit data-loss acknowledgement
toggle). A stock Apple iPod Classic 6G/7G (`0x05AC:0x1261`) is accepted for whole-disk
preparation only when macOS `diskutil` confirms its whole physical disk layout,
while DenPod USB Sync Mode (`0x1209:0x0001`) remains unconditionally refused.
Preparation skips slow journal checks on the freshly partitioned volume,
writes the bootstrap files and bundled firmware image, safely ejects, and
transitions automatically into the Apple-Device-Manager-guarded DFU scanner and
`--bl-inst` (never `--single`) bootloader install.

### 8.9 Safe mode

When the failure is one the firmware can survive — the storage and the files are
still readable, and what failed is a layer above them — the device can fall back
to a severely limited interface: *an album list, and playing.* No artists, no
playlists, no queue editing, no settings, no lyrics, no covers. Just enough to
listen.

It is reached by **holding Centre**: nothing happens for three seconds, then a
countdown appears above the room and runs for ten. Let go early and nothing
happens. Hold to the end and the limited interface opens.

The delay is the point. It is long enough that nobody arrives there by accident,
and it is offered only when the failure permits it — a refusal by the bootloader
cannot offer it at all, because there is no firmware running to draw an album
list.

**Which failures permit it is a testable condition, not a judgement call:** the
storage answers, the files can be enumerated, and the thing that broke is not the
layer that reads them.

### 8.10 What the app shows while it works

The companion mirrors the room — the same drawing, smaller, in the window above
the sync control — so a person can see from the laptop whether the device is
charging, syncing, being repaired or being updated, without picking it up.

That mirror is a real protocol requirement, not a decoration: the device has to
report its current state over USB **including while it is doing nothing else**,
which is a narrow channel that exists for this and for §8.5.

### 8.11 The risk budget

What the design accepts, stated so it can be tested:

- A device that fails to boot must be recoverable **with a cable and a Mac,
  within five to fifteen minutes**, without opening the case.
- No failure may require DFU **except a failed bootloader flash** — that is the
  one operation with no software way back.
- A refusal is never silent: if there is a screen, it says something.
- **And one thing it does not promise:** with no Mac nearby, a device in the room
  stays in the room. That is an accepted cost, written here rather than
  discovered by someone in a car park.

**One thing to verify on hardware:** whether Menu+Select still resets the device
when the firmware is dead. If that gesture is handled by software, it is
unavailable exactly when it matters most, and the risk budget above is worse than
it reads.

### 8.12 What this section hands to the rest

- **§9, the reason record and the state channel** are two more small things the
  device writes and reports.
- **§10, the bootloader must be able to draw the room and expose the disk**, which
  is what makes §1.4's ceiling tight.
- **§7, the app gains the mirror and the repair flow's gates.**
- **§14, three testable claims:** the raw image is verified before any write, the
  safe-mode condition holds, and the fifteen-minute recovery.

**Status: `SETTLED`**

**What it costs.** A bootloader that draws a room and serves a disk is a large
program in a small space (§1.4). A read-only service mode means an extra
confirmation in the middle of a repair. Safe mode is a second interface to build
and to keep working, for a state that should almost never occur. And accepting
that a device without a Mac nearby is stuck is a real cost paid by a real person.

**What it forbids.** No silent failure when a screen exists. No writable LUN
without consent. No repair without a verified raw image. No format anywhere except
the gated first installation. No duplicate detection invented to make the code
symmetrical. And no promise of recovery that does not hold with only a cable and a
Mac.
## 9. Storage

### 9.1 Four things live on the disk

| What | Written by | Read by |
|---|---|---|
| **Boot records** — manifest, firmware image, boot state | the companion (first install / Service Mode), or the firmware staging an inactive slot from `/.denpod/update.denpod` (Option A) | the bootloader |
| **State** — history, positions, queue, failure records | the device | the device, and the companion on sync |
| **Index** — one immutable file describing the library | the companion | the device |
| **Files** — audio, cover art | the companion | the device |

Read that table's second column carefully, because it is the whole of this
section: **for day-to-day music storage, the device writes only the State
partition.** The HFS+ music volume, index and audio files are still never written
by the device (§9.4). The one owner-approved exception on the boot partition is
**Option A self-update (`firmware/den_update.c`)**: over normal Sync Mode USB
the companion stages a signed dual-slot `DENPUPD1` package at
`/.denpod/update.denpod` on the HFS+ volume; on reclaim or clean boot the
firmware verifies the package's `ed25519` signature and SHA-256 on-device,
checks non-overlap against the music and state windows, writes only the
**inactive** A/B boot slot + manifest + `DENPSTAT` (`TRYING`), verifies the
write by read-back, and resets so the unchanged bootloader boots it with
automatic three-attempt rollback (§10.5).

### 9.2 The partition map

```text
Apple partition map
  boot      records, fixed slots
  state     append-only log, 64 MB
  music     HFS+, one volume
```

The boot partition is where the first stage's expectations have to be met, so it
comes early and its shape is not negotiable (§1.5). The order of the other two
follows from it.

The map the firmware reads is the MBR's, and the MBR's start and count words
carry no unit of their own: a table `diskutil` made (README Step 2) numbers in
512-byte sectors, and Apple's own tables number in 4 KiB blocks. The firmware
assumes neither. It reads the table both ways and exposes the state and music
windows only from the reading that validates — the state partition when §9.5's
log opens at its base, the music partition when an HFS+ volume header answers
there (the signature and version the HFS+ reader requires, primary at +1024 or
the alternate 1024 bytes from the volume's end). One entry of either kind
naming a span past the drive disqualifies that reading of the whole table, and
a table that validates under both readings differently — or under neither —
exposes no windows at all. **Measured 2026-12-12 at `19b582e`:** the firmware
host suite's `storage_mbr` cases (8, in `make -f mk/firmware.mk
firmware-test`) prove both encodings of one layout reaching the same two
windows over a drive large enough that the wrong reading also fits, with the
invalid, ambiguous and split tables refused; and in QEMU both encodings boot
bootloader → firmware → Root to the byte-identical frame, sha256
`179198203b906bf87992d0b88162f7ae31ec5e5929057dd1846e44db3cd86c2a`
(`tools/qemu/den_ipod_qemu.py`, `--mbr-units sector` for the diskutil
encoding). That is `tested` (§14.5) — QEMU is a model, and no device has run
it. At the same commit `firmware.bin` is 488,900 bytes (7,899,708 spare under
`DEN_IMAGE_MAX_BYTES`); the two dated sizes in §14.11 remain the record of
their own commits.

### 9.3 Why HFS+ stays

Not because it is good. Because §8's repair path is `diskutil` → `fsck_hfs` →
journal replay, and that is the only repair a person can perform without the
project's own software. Replacing HFS+ would mean replacing that with something
written from scratch, and a repair tool written by the same author as the bug is
the least trustworthy tool there is.

The journal stays **on**, for the same reason: it is the only thing that stops a
power cut during a sync from leaving half a catalog behind.

And one consequence worth stating: **only the companion ever writes the music
volume.** The single thing that can produce a dirty journal is a companion crash
or a cable pulled mid-sync — never the device.

### 9.4 The music volume is write-once

This is the decision the section exists for.

The device needs somewhere to keep listening history, the last position in every
item, the queue, and the failure records of §8.5. That is roughly sixteen to
thirty bytes per object, which at 250,000 objects is under 8 MB — and it is
tempting to put it in the music volume, because that is where files live.

**It does not go there.** It goes into its own partition, in its own append-only
format, and in exchange:

- the device has **no metadata writer at all** — no journaled transactions, no
  B-tree splits, no allocation, on the one volume a person cannot afford to lose;
- §2.7's promise that a corrupt write "may never reach the music" stops being a
  discipline and becomes a fact of the layout;
- the bootloader does not need a filesystem reader (§9.6), which is most of the
  space §1.4 was worried about;
- and HFS+ only has to be *read* on this device, which is a far smaller thing to
  get right than reading and writing it.

**The other half of that sentence is the transport (§16.8):** because the Mac writes
this volume, the device presents the **music volume alone** as a mass-storage LUN
while it is connected. Not the disk — a host that could see the state partition
could corrupt the record that explains a failure.

One consequence the plan carries: the volume is case-insensitive by default, so
a rename that differs from the device's path only in case is refused at plan
time, because the volume resolves the two as one file.

The price is a second format. It is a few hundred lines with a checksum, and it
replaces several thousand lines of the alternative.

### 9.5 The state partition

64 MB, formatted as an **append-only log of records**, each with a CRC-32C, and
compacted by rewriting the live set when the log passes a threshold.

- **Every write is an append.** Losing power halfway through an append costs the
  last record and nothing else.
- **Any prefix of the log is readable.** A record whose CRC fails is discarded on
  read, which makes a torn tail harmless by construction.
- **Compaction is idempotent**, so being interrupted during a compaction simply
  leaves the old log in place.

Sizing: 250,000 objects at 30 bytes is about 7.5 MB live. A busy year of appends
is a few megabytes. At 64 MB the device can run for years before it needs to
compact, and it compacts without the companion present.

### 9.6 The boot partition

Fixed records, no filesystem:

```text
header          magic, format version, board, checksum rules
manifest        the signed description of the installed image
image, current  the firmware
image, previous the firmware that was there before
boot state      which of the two to use, and whether it has proven itself
```

**The bootloader therefore needs no HFS+ reader**, no B-tree and no Unicode
tables to find three files — which is what §1.4's ceiling needed, and it is the
cheapest fifteen kilobytes in the project.

**Two image slots, not one**, and this is assumed rather than given: §7.8's joint
update flow creates a moment where a new bootloader runs an old firmware, and
having the previous image still on the disk is what makes that moment survivable
instead of a blue room. The slot is kept until the new image has booted and
passed its self-test once.

### 9.7 Block sizes, and the arithmetic behind them

HFS+ keeps one allocation bit per block, so the block size decides how big the
allocation bitmap is — and at 4 TB the choice is not cosmetic:

| Volume | Block | Blocks | Bitmap |
|---|---|---|---|
| 1 TB | 4 KiB | 244 million | 30 MB |
| 4 TB | 4 KiB | 976 million | **122 MB** |
| 4 TB | 32 KiB | 122 million | 15 MB |
| 1 TB | 32 KiB | 30 million | 4 MB |

**4 KiB on a 1 TB volume, 32 KiB on a 4 TB volume.** The slack a large block
wastes is half a block per file — about 16 KiB per track at 32 KiB, which on a
4 TB music volume is lost in the noise, while the bitmap it saves is over a
hundred megabytes of metadata that would otherwise be read and written.

### 9.8 Sixty-four bits, everywhere

4 TB is eight billion 512-byte sectors, and that does not fit in 32 bits. Every
sector number, every offset and every length in the block layer is 64-bit, and
§14 gets a test that proves a read above the 2 TiB line lands where it should.
The earlier tree already learned this lesson at the 128 GiB mark; the new ceiling
is one bit higher, and one stray 32-bit divide is all it takes to lose the top
half of a drive.

### 9.9 The index

One immutable file, written by the companion, read in slices by the device.

Each track is a **fixed record**: path, content hash, length, format, bitrate,
and offsets into the text tables. Alongside the records are the string tables,
the artist and album groupings, and — deliberately precomputed — the **sort
orders and the A–Z anchor table** that §6.2's letter ladder needs.

That last point is worth its own line. Sorting 250,000 items by artist and then
release year, with *The*, *A* and *An* ignored, is work the companion can do once
and the device should never do at all. The device's job is to find an offset and
draw.

The anchor table is a contract the reader enforces: the A–Z first values are
non-decreasing from A to Z, the reader refuses a table that goes backwards, and
the non-letter bucket carries no ladder order and is exempt on purpose (§6.2
gives it no letter).

`Unknown//Unsorted` is an ordinary entry in that file, carrying a flag that sorts
it last everywhere, rather than a special case in the reader.

### 9.10 Covers and text

**Covers are files** beside the music, because they are large, because they are
optional, and because a missing cover should cost one failed open and not a
corrupt index.

**Sonic DNA** shares the cover naming convention. During sync the Mac
decodes each uncached track locally, using the delivered audio for conversions.
It measures levels across all channels, samples the spectrum with windowed
FFTs and estimates rhythmic pulse from onset correlations. The Companion
can rank profiles by spectral shape, energy, dynamics, pulse and tempo.
Instrument and mood classification and the Find similar screen remain open.

`/Covers/<16 lowercase hex digits>.dna` is optional. DNS1 uses 128 bytes.
Bytes 0–3 are ASCII DNS1, 4–11 the index content hash, 12–85 the waveform
normalised to its loudest interval, 86–93 eight spectral bands, 94–97 energy,
dynamics, estimated BPM (zero when uncertain) and pulse strength. Bytes
98–123 are reserved and written as zero. Bytes 124–127 hold CRC-32C over
the first 124 bytes. Integers are little-endian. Size, magic, hash or checksum
failure discards the profile without preventing playback.

**Editorial text lives in the index**, because it is small, it belongs to the
record, and §5.7 already reserved a place on screen for it.

### 9.11 Spinning disk or flash

**Only the placement changes, not the layout.** On a spinning disk the companion
writes albums contiguously and in the order they will be played, because seek
time is the only thing the person will actually notice. On flash the same rule
costs nothing, so it is not worth a second code path.

### 9.12 Repartitioning

Allowed, and only as an explicit operation in the companion — for the case the
layout exists to serve, moving from a spinning disk to flash — under the same
gates as the first installation (§8.8): verified raw image first, typed
confirmation, and never reachable by accident.

It is a different act from formatting, and it is treated as one: repartitioning
preserves the music, and the app proves it did before it reports success.

**Status: `SETTLED`**

**What it costs.** A second format to write and to test, for the device's own
state only. A boot partition whose record layout is a compatibility promise that
cannot change casually. Two image slots instead of one. And a device that is
still, at bottom, HFS+ — with everything that means for the day HFS+ is
insufficient.

**What it forbids.** No metadata write by the device to the music volume, ever.
No second filesystem for the music. No dirty-journal bypass — the bootloader
refuses and the app repairs (§8). No 32-bit sector arithmetic. And no special
case for the unsorted bucket anywhere in the reader.
## 10. Boot flow

### 10.1 The chain

```text
BootROM          immutable, Apple's
  → bootloader   ours, in the slot Apple's first stage looks for
    → firmware   ours, in the records of §9.6
```

Three stages, and only the last two are ours to design. The first one is the wall
talking.

### 10.2 Two masters on the boot partition

§9.6 gave the boot partition fixed records: manifest, two image slots, boot
state. That is how **our firmware** is found.

But **our bootloader** does not live there. It has to live where Apple's first
stage looks for it, in Apple's image slot, with Apple's idea of an image. So the
boot partition has two layouts that must coexist, and each has its own master:

| What | Written by | Read by | Layout |
|---|---|---|---|
| the bootloader itself | the companion, over DFU | Apple's first stage | Apple's |
| manifest, firmware, boot state | the companion, over USB | our bootloader | ours |

That is worth writing down because it is the kind of thing that gets discovered
by a person with a dead device in their hand.

**On Apple's checksum.** The image Apple's stage loads carries one, and whether
that stage verifies it is the unknown of §1.5. We compute it either way: if the
stage checks it, skipping it means the bootloader never runs at all; if it does
not, the cost is a few lines. There is no version of this where computing it is
the wrong decision, and one experiment on a 6G answers both questions at once.

### 10.3 What the bootloader verifies

Before it jumps to anything, all of these, and any one failing means no jump:

- magic and format version;
- **board id** — a firmware for another board is refused, not attempted;
- load address and length, against the memory map of §12;
- **SHA-256** over the image;
- the **ed25519 signature** over the manifest, checked against the key in
  §10.4;
- the **boot state**, which decides *which* slot is tried at all.

### 10.4 One key

**Exactly one public key is compiled into the bootloader.** Not a list, not a
keyring, not a certificate chain with expiry dates that turn a working device
into a brick on a date nobody wrote down.

Rotating the key therefore means shipping a new bootloader, which means DFU. That
is a deliberate cost: losing a key is a rare event, and a device that keeps
working because its key never expired is worth more than a rotation path nobody
has ever needed.

### 10.5 Boot state

After self-test, a named slot promoted from trying to good and flushed to
disk earns a six-second confirmation in the root preview with the running
version when the previous slot is good and no refusal is recorded. A first
installation with an empty spare stays quiet. Input dismisses the notice.
Already-good boots, failed promotions and the
unnamed fallback do not announce an update. This confirms firmware startup.
A bootloader-only flash does not by itself promote a firmware slot.

| State | Meaning |
|---|---|
| `trying` | an image that has started but has not yet proven itself |
| `good` | started, passed its own self-test, and was promoted |
| `failed` | tried and did not prove itself |

The bootloader sets `trying` when it launches a new image. The firmware promotes
it to `good` after its self-test — *promotion is done by the thing being tested*,
because only it knows whether it works.

A fully verified `good` spare may also take over after the active slot's demotion
write fails. The bootloader attempts the `active_slot` takeover through the normal
state write, but a failed takeover does not veto the verified handoff. Firmware
promotion of an already-`good` slot therefore needs no write and does not fail just
because the persisted `active_slot` still names the other slot. This path never
promotes a `trying` slot, never skips image verification, and leaves a later boot
free to retry the takeover.

**Three starts without a promotion** mark the image `failed`, and the previous
slot takes over. With two slots and this rule, a bad firmware costs three boots
and then a working device, not a blue room.

If both slots are `failed`, or there is no valid image in either, the bootloader
refuses — and §8 takes over.

### 10.6 The timing budget

| From | To | Budget |
|---|---|---|
| power on | jump to the firmware | **< 300 ms** |
| power on | the first note | **< 2 s** |
| a press, from sleep | the first changed pixel | **< 100 ms** |

The first two are measured on a cold start. The third is the one a person feels,
and it is why sleep has to keep the clock and the RAM alive instead of
re-initialising from scratch.

### 10.7 What is drawn, and when

On a warm handoff the firmware keeps the inherited light level until saved
brightness is available. It skips redundant brightness writes. Paused audio
prefetch can yield to idle and disk standby. The first touch anchors the
wheel position. A reversal discards unreported motion in the old direction.
The firmware requests a 4 ms interval for 32 ms after each wheel edge, even
across a detent boundary. Dark paused idle is capped at 50 ms to leave time
for debounce and repaint. Charger idle and latched eject allow CPU idle
between USB polls. These are policy bounds in the firmware governor.

On wake the firmware draws pending changes into RAM before the display
service transfers dirty rows or restores lost panel memory. A failed wake
keeps the light off until a successful retry.

**Almost nothing, almost always.** §3.3's rule stands: a visible start-up exists
in exactly three cases — coming out of Apple's Disk Mode, a completely empty
device, and immediately after being unplugged from the companion.

In those three cases the screen shows **the room, and nothing else**: no logo, no
text, no progress bar. It stays until the first real screen is ready, and it
**never blocks** — a splash that waits to be seen is a loading screen, and §2
does not allow one.

Two hard rules:

- **Waking from sleep draws no start-up at all.** The first thing on screen is
  where the person was.
- **The panel may not flash** on wake. A white flash before the picture is the
  single most common way a resume looks broken, and it is forbidden rather than
  tolerated.

### 10.8 Order, and what may run in parallel

```text
clock and PMU
  → bootloader: ATA power, read records, verify, jump
    → firmware: panel and wheel up  ·  state partition opened
      → index opened  →  audio initialised  →  playback
```

**ATA and the panel come up together.** Everything else is ordered, because the
dependencies are real.

One ordering rule is deliberate and not obvious: **the index opens only after the
panel has a picture.** A screen that waits for a disk is worse than a disk that
waits for a screen, so if something has to be late, it is the disk.

### 10.9 Hard timeouts

Every step that waits on hardware has a limit, and reaching it is a refusal, not
a longer wait:

| Step | Limit | On expiry |
|---|---|---|
| ATA answering | ~2 s | refuse, show the room |
| records readable | ~1 s | refuse |
| image verification | ~2 s | refuse |
| index open | ~1 s | degraded (§8.1) — the music is still there |

The last row matters: failing to open the index is **not** a refusal, because a
device that cannot read its index can still play files. That is exactly the
condition §8.9's safe mode was written for.

### 10.10 The empty device

The bootloader **does not know whether there is music.** It verifies an image and
jumps; that is all it does. A device with a valid image and no library reaches
the firmware, and the firmware shows the red room of §3.4 because there is no
index to open.

Keeping the bootloader ignorant of music is not tidiness — it is the reason it
can be small enough to fit in §1.4's ceiling.

**Status: `SETTLED`**

**What it costs.** A bootloader that must satisfy Apple's first stage *and* our
own records, which is two formats in one partition. A single key that cannot be
rotated without DFU. A `trying`/`good` dance in which the firmware promotes
itself, which means a firmware that boots but lies about its self-test is not
caught. And a cold start under two seconds that has to be maintained as the
player grows, not merely achieved once.

**What it forbids.** No unsigned image, ever. No key list and no expiry. No splash
that blocks. No visible start-up outside §3.3's three cases. No panel flash on
wake. And no waiting on hardware without a limit.

## 11. Audio

This is the first section that is about the thing the product is for. Everything
before it described a device that holds music; this describes one that plays it.

It also settles a debt. §2.6 permitted gapless playback and an equaliser in a
single sentence, §4.7 put the equaliser in the settings list, and §4.4 put a
turning record on the screen — and none of it had a price until now. Two of the
three turned out to be cheap. The third was a hardware feature that had been
standing there the whole time and that nobody had looked at.

### 11.1 What belongs on this page

The path from bytes on the disk to volts at the jack, and the decisions that
path forces: which formats, in what arithmetic, at what rate and depth, how much
memory it holds while it runs, and where the volume lives.

Not on this page: what the index says about a track (§9.9), how a list is drawn
(§4, §5), what the companion's converter does before the file ever arrives
(§7.7), and how a failure is reported (§8). Where those meet this section, the
link is named and the decision stays where it was made.

### 11.2 The chain, end to end

```text
a file on the music volume
  → decoder                          fixed point, integer samples throughout
    → rate stage                     v1: nothing. The file's rate is played as it is
      → processing                   equaliser · ReplayGain. Bypassed means no multiply
        → digital master volume      the headroom stage, not the volume knob
          → DAC
            → analog volume          the volume the person actually turns
              → headphone amplifier   ·   line amplifier
```

Every arrow is a place where a bit can be lost, and the claim this section makes
is narrow and testable: **with the processing bypassed, the headroom stage at
0 dB and both volume stages at 0 dB, the samples that reach the DAC are the
samples the decoder produced.** Not "inaudible difference" — identical. That
claim is what makes fixed point worth its cost (§11.4), and §14 gets to test it.

### 11.3 What plays

| Format | Decoder arithmetic | Gapless by nature |
|---|---|---|
| FLAC | integer | yes |
| ALAC | integer | yes |
| WAV | none — the samples are the file | yes |
| AIFF | none | yes |
| MP3 | fixed point | only with the encoder's own timing data |
| AAC-LC | fixed point | only with the container's timing tables |

Six. The four lossless ones are integer formats: there is no precision question
to answer, which is part of why they are on the list. The other two are the
formats people actually have.

**Refused by the device, and converted at sync (§7.7):** Vorbis, Opus, HE-AAC,
WMA, APE, DSD. The first two are designed around floating point; their fixed-point
ports are the two most expensive things you can ask this core to do, and they buy
nothing that FLAC does not. HE-AAC is heavier than LC for an advantage that only
exists at bitrates nobody stores music at. The rest are a decoder written for a
format almost nobody keeps a library in. This is not a purity argument: the day a
library full of Opus files shows up, the sync converts it and the person hears no
difference.

**"Cannot play" is a property of the file, written into the index at sync, not a
surprise at playback.** The device never attempts a file the index has marked
unplayable. That way an unplayable file is a decision made once, with a Mac
available, instead of a silence in the middle of an album.

### 11.4 The arithmetic

**Fixed point, integer samples from the decoder to the DMA.** No floating point
anywhere in the audio path, which is not a preference but a consequence of §1.2:
there is no FPU on this chip.

For these six formats this is not a compromise. FLAC and ALAC are integer
formats; decoding them exactly is what they *are*. Fixed-point MP3 is the
canonical implementation and the difference to float sits far below the format's
own noise floor. AAC-LC is the most demanding of the six and the fixed-point
ports of it are transparent at the bitrates people use. The place where fixed
point genuinely hurts is HE-AAC and Opus — which is the same boundary that
produced §11.3, seen from the other side. That is not a coincidence.

What it costs is three things, and only one of them is arithmetic:

- **Speed.** Every divide is a library call of tens of cycles rather than an
  instruction. Anything with a division in it — resampling, time-stretch,
  computing a ReplayGain scalar — is expensive here, which is why two of those
  are in §11.15.
- **Volume of code.** Guard bits, saturation and 64-bit accumulation are written
  out where floating point would have given them away.
- **Headroom.** This is the real cost. With floating point two gains can be
  stacked without thinking; with integers every stage has to *declare* how much
  headroom it takes and the clamp has to be proven rather than hoped for. §11.11
  and §11.12 are where that becomes visible.

Metadata scanning stays in the same budget: the ReplayGain reader takes a
caller-owned scratch buffer and walks container headers through a read callback,
bounded to 1 MiB from the start of the file and 1,024 reads, skipping large
bodies by offset — no heap, no divide, no float (§11.12).

And what it buys, which outweighs all three: **integers are reproducible.**
Floating-point results move with compiler version and optimisation level; integers
do not. So the claim at the end of §11.2 is a test that either passes or fails,
not a measurement with a tolerance. For a project whose whole method is recorded
evidence (§14), that is worth more than the speed.

### 11.5 Rate

**32, 44.1 and 48 kHz play natively. Everything above 48 kHz, and any rate the
firmware does not accept, is converted to 48 kHz by the companion.** There is no
sample-rate converter in the firmware at all.

The codec is the I2S clock master and has a distinct clock setting for 44.1 and
48 kHz; the SoC derives its own I2S divider from the rate; the master clock is
12 MHz from the oscillator with a divider of two. 32 kHz plays natively through
the codec's 48 kHz mode with the master clock reduced to 8 MHz, and the equaliser
carries 32 kHz coefficients alongside 44.1 and 48. The companion tracks 32 kHz
as a native copy rather than normalising it. So the hardware follows the file
rather than the file being bent to the hardware. The firmware path is
host-tested; the 8 MHz clock switch and whether it clicks still wait for a
device run (§14.7).

Two consequences worth stating plainly:

- **A playlist that mixes 32, 44.1 and 48 makes the clock change between tracks.**
  The change is muted deliberately; it is not hidden, and it is not a gap in the
  music.
- **88.2 → 48 is a real resampling, not a halving.** It costs nothing that
  matters, because it happens on the Mac during a sync, where there is idle time
  to spend. It does mean there is no "88.2 stays 88.2" path, and that 88.2 is a
  future experiment rather than a promise.

### 11.6 Depth

**16-bit, left and right interleaved, straight into the I2S transmit peripheral by
DMA.** That is what the DMA engine is configured for and what the path is built
around; it is also what every format in §11.3 hands over in practice.

**24-bit is not claimed.** If the codec and the I2S path turn out to carry it
cleanly, that is a measurement and a later decision — but nothing in this design
depends on it, and a 24-bit file is converted to 16-bit at sync rather than
truncated on the device where nobody would notice until they did.

### 11.7 The buffer

**Measured in seconds of audio, not in bytes, and the largest consumer of memory
in the map of §12** — a ring of chunks rather than one block, because the DMA
gathers across a descriptor list (§12.9).

The reason it is large is not latency, it is the disk. A spinning disk that can
sleep between refills is worth more battery than a small buffer is worth memory
(§12 will have to find the space). Flash has no spin-up, so the refill policy is
different and the buffer is the same — one size, two policies, and no second code
path.

Two rules that keep this from becoming a tuning exercise:

- **The number of seconds is measured, not chosen.** It goes into this document
  when there is a measurement behind it, and until then the section stays honest
  about not having one.
- **The buffer always holds the beginning of the next track**, because gapless
  (§11.8) needs it there before the current one ends.

### 11.8 Gapless

**Required, and only real.** No track boundary gets a silent gap that was not in
the recording, and no crossfade is inserted to disguise one.

Three sources of timing, and the decoder honours whichever is present:

| Format | Where the timing comes from |
|---|---|
| FLAC, ALAC, WAV, AIFF | the format itself — sample counts are exact |
| MP3 | the encoder's delay and padding, in the LAME tag or the Xing header |
| AAC-LC | the container's timing tables |

**Where the data is absent, the person gets a short and honest silence.** That is
the part that is easy to get wrong: a decoder can always *pretend* to be gapless
by fading, and the result sounds smooth and is a lie. §2.3 already forbids the
device doing something it was not asked to do; this is that rule applied to a
millisecond.

The cost is structural: **the end of a track is never handled in isolation.** The
decoder reads across the boundary, so the buffer must contain the start of the
next track before the current one runs out (§11.7), and a seek to the last second
of a track still has to decode into the next one to know where to stop.

### 11.9 Seek

**Sample-accurate for the lossless formats, frame-accurate for MP3.** A frame is
about 26 ms, so a frame-accurate seek is a musical seek; a sample-accurate seek
is a claim only the lossless formats can honestly make.

Variable-bitrate MP3 needs a table to seek in, and some files carry one and some
do not. **Where it is missing, the sync writes a sparse seek table.** It is
sparse on purpose: twelve anchors per track at eight bytes each, across 250,000
tracks, is 24 MB — which is not a file you read while starting up.

So it does not live in the boot path. The seek table is a separate region of the
same index file, present only for the files that need it, and opened on the first
seek rather than on the first frame. **The index grows; its access does not.**

### 11.10 Volume

My first proposal for this was one stage in the codec. The codec has three, and
they do different jobs. This is what the datasheet and a working driver on this
exact chip both say:

| Stage | Register | Domain | Step | Range |
|---|---|---|---|---|
| Digital master | `MSTxVOL`, 18h/19h | digital, after the DSP, before the DAC | 0.5 dB | +12.0 to −102 dB |
| Headphone | `HPxVOL`, 1Ah/1Bh | analog, after the DAC | 1.0 dB | +12 to −60 dB nominal |
| Line | `LINExVOL`, 1Ch/1Dh | analog, after the DAC | 1.0 dB | +12 to −60 dB nominal |

**The volume the person turns is the analog stage.** That answers the question
that started this: **low volume does not cost bits**, because the attenuation
happens after the DAC. The alternative — attenuating in the digital stage — throws
away resolution at exactly the volumes people listen at quietly, and it is the
mistake most software players make.

**The digital stage is headroom, not a second volume knob.** It exists so the
equaliser can boost without clipping (§11.11), which is precisely the job the
working driver gives it. The equaliser, however, applies that headroom **in
software**, after its own biquads and before the int16 clamp (§11.11): a codec
register sits after the 16-bit I2S interface and cannot stop an overflow that
happened upstream of it. **The codec's digital stage therefore stays at 0 dB**,
and §11.2's order is logical, not numerical. Both stages change without a click: the digital one
through a hardware ramp of an eighth of a decibel per sample, which crosses
60 dB in about eleven milliseconds, and the analog one at a signal zero crossing.
**Nothing in software has to fade the volume**, and that is why the pause and
resume of §11.13 can be handled by a mute bit instead of a fade routine.

**The volume limit is a ceiling on the analog stage's register value.** Every
other stage in the chain can only attenuate further, so the limit cannot be
bypassed by a file, an app, or a clever path. That is the property that makes it
a limit rather than a suggestion.

**The ladder is a measured table.** The datasheet says so itself: at the bottom
of the range the actual attenuation is nearer −58 dB than −60, and the step size
deviates from one decibel. So the number of steps the person sees comes from a
measurement, not from arithmetic on a formula — and the same measurement goes
into §14.

**Two smaller things follow.** The line amplifier is a separate output with its
own volume and its own power control, and by default it is off; the headphone
volume must never be pushed to it, or a dock or a car adapter attenuates twice.
And the amplifier's supply mode is chosen to follow the *signal* rather than the
volume setting, which is what keeps heavy attenuation from costing power as well
as resolution.

### 11.11 The equaliser

**Software, fixed-point biquads, after the decoder; the headroom is this
stage's own.** The codec's own tone control is bass and treble with a selectable
corner frequency — useful, and not an equaliser.

Three rules:

- **Bypassed means no multiply.** Not "coefficients set to unity" — the stage is
  skipped, so §11.2's claim survives with the equaliser in the chain but off.
- **Every band declares its headroom**, and the headroom stage is set from the sum
  of the boosts. A preset that boosts 9 dB therefore cannot clip, because the
  9 dB was taken out before it was added back — here, after the biquads and
  before the int16 clamp, because the codec's digital stage sits past the 16-bit
  I2S (§11.10).
- **Clipping is a test, not a hope.** A test drives every preset plus the extreme
  of the user's own curve with full-scale material and proves the output never
  leaves the integer range.

Presets plus one curve of the person's own, which is what §4.7 promised and all
it promised.

### 11.12 ReplayGain

**Read from the tags, applied as one scalar, off by default.** Per track and per
album, because the album mode is the whole point of the tag — it preserves the
relative loudness a mastering engineer chose.

**Tags are looked for past the header window too.** A 64 KiB prefix is scanned
first; when the container says its metadata continues (large cover art or
padding before the ReplayGain frame), a bounded stream scan walks the container
headers — ID3v2, FLAC metadata blocks, WAV chunks, MP4 atoms — skipping big
bodies by offset and reading only small tag bodies into a caller-owned scratch
buffer. It reads at most 1 MiB from the start of the file and makes at most
1,024 read calls, with no heap, no divide and no floating point (§11.4). A tag
that sits beyond that remains unseen rather than costing an unbounded scan.

Off by default is not timidity. A device that quietly changes the loudness of
someone's library without being asked has broken §2.3. When it is on, it shares
the headroom stage with the equaliser, so the two together are bounded.

### 11.13 Who yields, and what never does

Decoding has a deadline; the interface has a budget; both cannot always be met at
once. The rule:

- **The decoder runs in bounded slices and hands the CPU back between them.** It
  is not a task that runs to completion. That is what makes a worst case
  measurable in *slices* rather than in *tracks*.
- **The interface yields, but never freezes.** The animation drops frames and
  keeps moving; it does not stop, and the device does not become unresponsive to
  the wheel. §6.7's 33 milliseconds from tick to pixel survives a busy decoder,
  because the wheel is polled and the slot is reserved.
- **Sound is never the thing that gives way.** A dropped frame is an annoyance; a
  stutter is a defect. If a slice deadline is ever missed, that is a bug with a
  number attached to it, not a tuning knob.

### 11.14 A bad frame

One damaged frame is skipped, silently, and playback continues. A file that keeps
failing is noted in the state partition's log (§9) and skipped, and the queue
carries on.

**No dialogue box**, because there is nobody to ask and the alternative is a
device that stops in the middle of an album to report a problem the person cannot
act on. §8 owns the failures that need a person; this is not one of them.

### 11.15 What is not here

- **Crossfade.** It costs a second decoder running at once and a doubled buffer,
  which would change the memory map of §12. Deferred to v2 by explicit decision,
  and it is the only audio feature whose return changes an earlier section.
- **Speed change for spoken word.** Pitch-preserving time-stretch without an FPU
  is the most expensive signal processing in this entire design. Deferred to v2
  as a deliberate "not yet" rather than a forgotten feature.
- **On-device sample-rate conversion.** Nothing in the firmware converts a rate.
- **Spectrum analysers and VU meters.** They compete with the decoder for the same
  cycles and §11.13 says who wins.
- **USB audio.** The 6G is a USB device, not a host; there is no path from a dock
  cable to a DAC. This is §1.2's "no network" in another form.

### 11.16 What this section hands to the rest

- **§12, the buffer is the largest consumer** in the map, and it is sized in
  seconds by measurement. **The decoder is sliced, not blocking** — the scheduler
  has to be built to hand out and take back the CPU. **The volume is two hardware
  stages with fixed roles**, so there is no software mixer in the architecture.
- **§13, no floating point in the audio path** is a build rule, and it needs
  something that fails the build rather than a convention.
- **§14, five tests:** the bit-exact claim, gapless across all six formats, the
  measured volume ladder, the clipping proof, and the slice deadline.
- **§16, one thing to carry over:** the codec will not work without a block of
  undocumented register writes. A working driver on this chip performs them with
  the comment *"Ask Cirrus or maybe Apple what the hell this means"* attached.
  Whatever we do next, we either rediscover that block or copy it — and knowing
  that in advance is worth more than the paragraph it takes to write down.
- **§7, the converter's targets:** 48 kHz and 16-bit are what the device accepts
  above the native families, and the sync arithmetic of §7.7 uses those numbers.

**Status: `SETTLED`**

**What it costs.** Six decoders is six things to maintain and test, and it is the
maximum this project can carry. Fixed point costs guard bits, saturation and a
declared headroom budget in every stage, plus a volume ladder that has to be
measured on a bench. A buffer large enough to let a disk sleep is memory §12
cannot spend on anything else. Gapless makes the end of a track structurally
inseparable from the beginning of the next. And choosing 48 kHz as the ceiling
means an 88.2 file is resampled on the Mac, and a mixed playlist changes the
clock between tracks.

**What it forbids.** No floating point in the audio path. No sample-rate
converter in the firmware. No volume implemented as digital attenuation, and no
volume limit that any other stage can get around. No second decoder in v1, so no
crossfade. No 24-bit claim until it is measured. No silent gap presented as
gapless, and no crossfade dressed up as a fix for one. And no track skipped at
playback for being unplayable — that was settled at sync.

## 12. Architecture

This is the section that gives the parts names and edges, and the one that owes
§1.3 an answer: where the 64 MiB goes.

It is also the section where a claim from §9 and §11 has to survive contact with
how this machine actually works — a buffer that was going to be one large block
until the DMA turned out to gather, and an address space that turns out to be
doing a job nobody had asked it to do.

### 12.1 What belongs on this page

The six layers and the second program, the line above the hardware, where reuse stops, the folder
layout, the memory map, who may allocate, who may run, how a disk read happens,
and what the screen is drawn into.

Not on this page: which language each part is written in (§13), how any of it is
proved (§14), what it is called (§15), and what comes across from the previous
repository (§16).

### 12.2 Six layers and a second program

| # | Part | Its one job | May use |
|---|---|---|---|
| 1 | Core | Scheduling, time, memory arenas, interrupts, the watchdog | nothing |
| 2 | HAL | The only code that touches a register | 1 |
| 3 | Services | Storage, audio, display, input, the state log | 1, 2 |
| 4 | Formats | Decoders, the HFS+ reader, the index reader | 1, 2, and 3 for I/O |
| 5 | Model | Library, queue, and what is playing | 4 |
| 6 | Screens | The rows of §4.3, drawn by §5's rules | 5, 3 |
| — | Boot chain | §10: verify, then jump. A **separate program** that links 1–3 only | 1, 2, 3 |

Six layers and a second program. **The arrow only points one way**, and the boot
chain is not a seventh layer but a smaller program built from the same tree — the
mechanism §12.14 uses to keep its loaded payload inside MOVE's 96,256 bytes.

**No layer is skipped.** A screen does not read the disk; it asks the model, which
asks a format, which asks storage. That costs a call and it is the price of a
change staying local, which is the only reason to have layers at all.

**The rule is enforced, not agreed.** Each layer's directory has one public
header; the build compares the includes against an allow-list and fails on a
violation. A convention that is checked by review is a convention that survives
until the first deadline.

### 12.3 The abstraction line

**Registers only in the HAL.** Above it, everything is functions and structs with
a fixed vocabulary; a register address anywhere else is a build failure in the
same check as §12.2.

**Board differences live in `board/`,** and shared code never asks which board it
is on. This was already right in the previous repository and it is carried over
deliberately: the condition is not "if 6G" but "the board provides this".

*The cost is real:* every register write goes through a call, and the HAL has to
be complete. An HAL with a gap gets bypassed once and then forever, so the
allow-list is what makes the line hold.

### 12.4 The one thing the MMU is for

This core has an MMU, and the honest answer is that we use it — not for virtual
memory, which we do not have, but because **it is the only way to say which
regions are cacheable.**

A working firmware on this chip does exactly this at boot: it builds one section
table, identity-mapped in 1 MiB pieces, marks DRAM cacheable, marks the peripheral
window uncached, **maps DRAM a second time 1 GiB higher as an uncached alias**, and
sets the one bit that turns the MMU on. It never changes the table, never creates
an address space, and never takes a fault for a reason a person would notice.

All three parts of that are load-bearing here:

- **Uncached peripherals**, or a register write gets coalesced in a write buffer
  and the device does something inexplicable.
- **Cached DRAM**, or the firmware runs at the speed of an uncached memory bus.
- **An uncached alias of DRAM**, which is the useful one: a DMA buffer gets an
  address the CPU can read and write while the device is also reading it, with no
  cache cleaning in the hot path. §12.9's audio ring is built on it.

So the refusal in §12.18 is "no virtual memory", not "no MMU" — the second would
be a lie about the hardware, and the first is a decision about us.

### 12.5 Where Rockbox ends

**We reuse its knowledge and not its code**, with one exception.

What is knowledge, not design: which registers the codec needs, including the
block of undocumented ones §11.16 names; the order in which the peripheral clocks
come up; the disk's power and timing behaviour; the shape of a DMA descriptor
chain. None of that is a design anyone would choose — it is a description of a
chip — and rediscovering it costs months.

What is design, and therefore ours: the layers, the scheduler, the index, the
screens, the state log, the boot records.

**The exception is the decoders** (§11.3). Six formats in fixed point is years of
work, the result is arithmetic rather than architecture, and the licence — GPL-2 —
is compatible with ours. Porting them is the one place where "not invented here"
would be a costly kind of pride.

**And the consequence has to be said out loud:** one ported decoder file makes the
firmware GPL. That is not a footnote, because §15 was going to decide the name and
licence freely. It no longer can.

### 12.6 The folder layout

```text
shared/              what both programs compile
  core/              scheduler · time · arenas · interrupts · watchdog
  hal/               one header and one implementation per peripheral
  board/
    6g/              the only place that knows a board exists
    7g/              a second directory, not a second code path
  services/          storage · audio · display · input · state log
  formats/           hfsplus/ · index/ · decoders/
  model/             library · queue · playback
  ui/                layout · text · the room · the screens
bootloader/          main · verification · records · the room
firmware/            main · the handshake from §10
tests/
  host/              the fake HAL and every suite that runs on a Mac
  device/            what only hardware can answer
tools/               build · image · checks
docs/                this file and the runbooks
```

Two rules make this more than a filing cabinet. **`bootloader/` may not include
anything above the services layer**, which is what §12.14 checks. And **`board/`
contains no shared logic**, only the facts of a board — the moment a `board/`
file grows an `if`, the abstraction has failed somewhere above it.

### 12.7 The map, and what went wrong the last time

The previous map divided DRAM into seven fixed regions and gave audio 24 MiB —
about 136 seconds at 44.1 kHz. It was written down before anyone knew how long the
buffer had to be, and then treated as a property of the machine.

Three faults, and the new map exists to avoid all three:

1. **A chosen number became a fact.** 24 MiB was a budget; it read as a
   measurement.
2. **Fixed regions punish both directions.** An underspend is wasted forever, an
   overspend is a hard failure, and neither is visible until something breaks.
3. **It divided by subsystem rather than by need.** An 8 MiB "image" region
   assumed the firmware is one linear blob — while what actually has to fit is a
   bootloader payload under 96,256 bytes in an entirely different partition
   (§1.4, §10), beside the separately bounded TTB and stack.

### 12.8 Four regions and a status column

Four regions, and **every number carries the reason it exists**:

| Region | Owner | Size | Status |
|---|---|---|---|
| Code and constants | the linker | the image the loader accepts | bounded |
| The audio ring | audio | seconds × bytes per second | **measured** (§11.7) |
| The index page cache | formats | a whole number of 4 KiB pages | provisional |
| The working set | core | framebuffer 153,600 · decoder scratch · stacks · HAL buffers | derived and computed |
| Reserve | nobody | what is left | — |

Four statuses, and a number without one is not allowed into the table:

- **derived** — arithmetic from a hardware fact. The framebuffer is 320 × 240 × 2
  because that is the panel.
- **computed** — a worst case worked out per subsystem and written next to it.
- **measured** — a number that came from a run, with the run named.
- **provisional** — a chosen number, marked as such, waiting to be replaced.

The page cache is the one honest *provisional*: a cache may be any size, and the
only requirement is that it is faster than the disk. Its cap is a decision that
does not need a measurement to be defensible, only a label.

The atlas of §5.8 is part of the image budget. The pinned compiler’s
`arm-elf-eabi-size build/firmware/atlas/den_ui_atlas.o` reports 93,754 bytes
with the Now Playing type size included.

**This section therefore stays partly open on purpose.** §1.3 deferred the map
rather than invent it; writing a table of six confident numbers now would repeat
the exact mistake §12.7 describes. What is settled here is the *shape* and the
*rule*. The audio region gets its number when there is a measurement behind it,
and until then it says so.

### 12.9 The audio ring

**A ring of fixed chunks, not one block** — correcting what §11.7 first assumed.

The DMA on this chip walks a linked list of descriptors, so a transfer can gather
across memory that is not adjacent. That removes the reason to reserve one large
contiguous region: the ring can take whatever is free, in pieces, and the
descriptors do the joining.

Two consequences that make it cheap as well as possible:

- **The CPU reads the ring through the uncached alias** (§12.4), so a half-written
  chunk is visible immediately and no cache is cleaned between refills.
- **The ring is a power of two of chunks**, so advancing is a mask rather than a
  modulo — and there is no integer divide on this chip (§1.2) to do the modulo
  with.

The size in chunks follows from the size in seconds, which is a measurement.

### 12.10 No heap

**No general-purpose allocator.** Every subsystem owns one arena, sized at compile
time, separated from its neighbours by a guard region that a test can check.

Dynamic allocation exists only inside an arena and only against a ceiling. A
subsystem that cannot state its worst case does not get to allocate.

*The cost is that every subsystem has to know its worst case before it exists*,
which is uncomfortable early and is the reason the map stays honest later. A
firmware with a heap has a memory bug waiting for the one input nobody tried; a
firmware with arenas has a compile error.

### 12.11 One thread of control

**Cooperative, single-threaded, and sliced** — the model §11.13 already requires
for the decoder.

- One stack of control; each part runs until it yields, and yields at a boundary
  it declares.
- **Interrupts set a flag and return.** Nothing decodes, allocates or draws inside
  an interrupt. On a machine with no atomics (§1.2) there is no other honest
  option: a shared variable touched from two contexts is a bug with no way to
  prove it is not.
- **A watchdog on the yield loop**, which reports the part that failed to yield
  rather than resetting silently.

*The cost is that one forgotten yield freezes the device*, and it cannot be
prevented by review — only by the watchdog and by a test that drives every screen
and every decoder through a full pass.

### 12.12 I/O as state machines

**No spin-waits on hardware.** Every disk request is a state machine with a
completion, driven from the yield loop, so a read that takes 30 ms does not stop
the screen from drawing.

This reads worse than a `while` on a flag and it is the price of §11.13's promise
that the interface never freezes. The watchdog from §12.11 covers the case where a
state machine never completes.

### 12.13 The index

**A page cache of 4 KiB pages over the index file, and a second path that bypasses
it.** The boot path reads the header and the A–Z anchors directly, because those
are needed before anything else works and a cache miss there would be a delay at
the worst moment.

Two paths into one file is a real cost, paid deliberately: the alternative is
either a slow start or a cache primed before it can be used, and both are worse
than one function that is documented as the exception.

Sort orders and anchors are read through the cache after the boot header. The
v1.1 artist/album directory entries, hash entries and every binary-search step
that reads them are a second, explicit direct path through the file callback.
Those reads are included in `reads`/`bytes`, but not in `bypass_reads`/
`bypass_bytes`; the counters therefore do not present all non-cache reads as
boot-header bypasses. Routing those directory reads through the cache instead
would be a separate measured decision, not a documentation edit.

### 12.14 What the bootloader contains

| It may contain | It may not contain |
|---|---|
| ATA reads, the boot records, verification (§10) | decoders, the index, the library |
| The room, drawn (§5.3, §8.2) | the screens of §4.3 |
| The state partition's reason record | any HFS+ write |
| Panel, clock, power bring-up | anything that knows what a track is |

**The list is enforced by the build, not by agreement.** The bootloader links only
the core, the HAL and the services it names, and the link fails if the loaded
image crosses MOVE's 96,256 bytes or `.bss` outgrows the rest of MOVE (§1.4).
A size limit that is checked on every build is a design constraint; one that is
checked before a release is a discovery.

Everything shared is compiled twice from one source. Two copies of a source tree
is how a bootloader and a firmware drift apart until the bootloader verifies
something the firmware no longer produces.

### 12.15 The ABI

Plain C, and four rules:

- **One error enumeration, returned by value.** No errno, no global, no exception
  mechanism to unwind with. The one enumeration is `shared/core/den_err.h`: a
  `typedef int32_t den_err` and its seven names, and every caller returns it.
- **No `longjmp`.** A control flow that can leave a function without returning
  from it cannot be proved to release what it took.
- **No hidden context pointers** except where a driver genuinely needs one, and
  then it is the only argument.
- **No callback that takes a `void*`** where a typed structure would say the same
  thing.

None of this is stylistic. On a machine with no atomics and one thread of control,
the readable data flow *is* the correctness argument.

### 12.16 The screen

**One framebuffer in DRAM, fed to the panel by DMA, redrawn by dirty rows.**

- The framebuffer is 153,600 bytes — derived, not chosen (§12.8).
- **No double buffer.** A second 150 KiB buys tearing that nobody sees on a
  320×240 panel at these frame rates, and it is 150 KiB the audio ring would
  rather have.
- **Redraw is by dirty rows**, so a highlight moving one row does not redraw a
  screen.
- **The room animates inside its own rectangle** (§5.3), so a four-second cycle
  never redraws the list beneath it. This is the reason the room is at the top of
  the screen and the list is below it, and it is an architectural reason rather
  than a layout preference.

### 12.17 The test seam

**The HAL is the only seam.** Everything above it builds and runs on a Mac
against a fake HAL, and §14's suites use that, which is what makes a claim like
§11.2's bit-exactness testable without a device on the bench.

*The cost is that the fake HAL is code to maintain and can drift from the real
one.* The guard is §14's rule that every behaviour the fake implements is also
exercised on hardware before a section calls itself settled.

### 12.18 What this section refuses

- **No virtual memory, no second address space, no demand paging, no protection
  between parts.** The MMU is on (§12.4) and it is a cacheability table, built
  once, never changed.
- **No dynamic linking and no plugins.** An image is verified and jumped to.
- **No RTOS.** One thread of control (§12.11).
- **No filesystem abstraction.** There is one filesystem on one partition and
  pretending otherwise would cost a layer and buy nothing.
- **No C++ runtime.** No exceptions, no RTTI, no allocation behind the scenes.
- **No libc beyond a named set** — the memory and string functions, and integer to
  text. Everything else is written here, because everything else is where a libc
  assumes a heap or a divide.
- **No heap** (§12.10).

### 12.19 What this section hands to the rest

- **§13, the build rules that enforce this section:** the include allow-list, the
  no-floating-point check in the audio path, and the bootloader's size limit.
- **§14, tests this section creates:** the arenas' guards, the watchdog's report,
  a full pass over every screen and every decoder without a missed yield, and the
  fake HAL's agreement with the hardware.
- **§15, the licence is no longer free** (§12.5), and the symbol prefix has to suit
  a folder layout that already exists.
- **§16, what is carried over is knowledge, not code** — plus the decoders, which
  are the one exception and the reason §15's licence question is already answered.
- **§11, one correction back:** the audio buffer is the largest *consumer*, not the
  largest contiguous allocation.

**Status: `SETTLED`**

**What it costs.** A call for every register write and a fixed vocabulary the HAL
must be complete in. A build check that has to exist before the first line of
either program. A memory map that stays partly open until hardware is measured,
which will feel unfinished to anyone reading it for reassurance. A fake HAL to
maintain, a watchdog that reports instead of resetting, no heap, no second thread,
and an MMU that has to be set up correctly at boot or the device behaves
unpredictably for reasons that look like driver bugs. And a licence that is no
longer a free choice.

**What it forbids.** No layer skipping a layer. No register above the HAL. No
`if` in `board/`. No virtual memory. No heap. No second thread. No spin-wait on
hardware. No callback carrying a `void*` where a type would say it. No double
buffer. No number in the memory map without a status. No plugin, no RTOS, no
filesystem abstraction, no C++ runtime, and no libc at all beyond a named handful
of functions.

## 13. Language per layer

§0.8 promised that every choice here would state its toolchain cost as evidence
rather than preference. This section is the one where that promise is easiest to
keep, because most of the numbers already exist: the previous repository built and
measured on this exact core, and the results are in §13.10 and §13.8.

### 13.1 What belongs on this page

Which language each part is written in, what may not be written at all, which
constructs are refused, which flags are fixed, and which checks the build performs
on every commit.

Not on this page: the layers themselves (§12), what is proved and how (§14), the
symbol prefix (§15), and the licence — which §12.5 has already settled, because
ported decoders decide it.

### 13.2 The table

| Part | Language | Notes |
|---|---|---|
| Core, HAL, services, formats, model, screens | C99 | freestanding, no hosted library |
| The boot chain | C99 | the same source, a smaller subset of it (§12.14) |
| Assembly | ARM, on a closed list (§13.4) | |
| Decoders | C99 | ported (§12.5), including their own assembly |
| The companion | Swift | §7, unchanged |
| Host tooling | Python 3 | standard library only (§13.13) |

**One language for the device, and it is C99.** Not because C is elegant — it is
not — but because every property this machine demands has a fifteen-year-old
answer in it: freestanding, no runtime, predictable size, and a compiler with a
proven record on this exact core.

### 13.3 The two alternatives, and why not

**C++ is refused for the device.** What people want from it is RAII and
templates; what is left after `-fno-exceptions`, `-fno-rtti`, `-fno-threadsafe-statics`
and no allocator is C with more syntax and a larger image. It is not permanently
closed: if the screens layer becomes unmanageable, C++ is admitted **only there**,
with those three flags, and only with the size delta recorded in this document.
That is a later revision's decision, not this one's.

**Rust is refused, and the reasons are specific rather than stylistic:**

- **There is no officially supported bare-metal ARMv5TE target.** It is a
  hand-written target specification, owned by whoever writes it, and revalidated
  on every toolchain move.
- **There is no CAS instruction on ARMv5TE.** On Linux the kernel supplies one; on
  bare metal nothing does, so `target_has_atomic` is empty and with it go `alloc`,
  `Arc`, and most of the surrounding ecosystem. A design with no heap (§12.10) is
  not the design that most needs them — but it is also not the design that can use
  them at all.
- **Rust images are generally larger than C's**, with `core::fmt` and the moves of
  large structures as the two well-known traps. A bootloader with a 96,256-byte
  MOVE payload ceiling is the worst possible place to discover the real number.

**Efficiency is not the deciding argument either way**, and saying so is the
honest part. On this machine the cycles are in the fixed-point inner loops — where
the answer is hand-written ARM assembly, which the vendored decoders already carry
— in memory bandwidth, and in not doing work at all: a bigger buffer, fewer
redraws, no divide inside a loop. None of that is a language decision.

What Rust genuinely buys is memory safety and expressiveness. This design already
buys both in another currency: no heap, one thread of control, arenas with guards,
and one narrow ABI (§12), checked by tests rather than by a compiler (§14).

*If this were a new Cortex-M design the answer could differ. It is not.*

### 13.4 Assembly, on a closed list

- The entry point and the vector table.
- The MMU and cache set-up of §12.4.
- Nothing else.

Inline `asm` is permitted only in the HAL. **The list is closed**, and adding to it
is a change to this section rather than a change to a file — because these are the
files nobody can review for correctness by reading them.

### 13.5 No recursion

**Banned.** §12.10 requires a stack worst case computed per subsystem, and the
stack depth of a recursive function is a property of the *data*, not of the code:
it cannot be bounded by reading the function.

So the catalog walk carries an explicit stack, and the B-tree descent carries an
explicit stack, and both look more mechanical than their recursive versions. That
is the price, and it is paid once per walk.

### 13.6 What may not be written

- **No VLAs.** A stack that depends on a value is a stack that cannot be budgeted.
- **No `malloc`** and no allocator of any kind (§12.10 owns the arenas).
- **No unbounded string functions** — `strcpy`, `strcat`, `sprintf`, `gets`. The
  functions that replace them take a length and return what they wrote.
- **No unions for type punning.** `memcpy` between two types says the same thing
  and does not depend on a compiler's tolerance.
- **No `goto`** except a forward jump to a single error exit inside one function,
  which is the one idiom that makes C's error handling readable.
- **No implicit narrowing.** `-Wconversion` enforces it; the rule is here so that
  a silenced warning reads as a decision instead of an accident.

### 13.7 Types at every boundary

**`stdint.h` fixed-width types across every interface.** No `int`, no `long`, no
`char` whose signedness is a platform fact. `bool` from `stdbool.h`. An enum that
crosses an interface is given an explicit width, because the default width of an
enum is a compiler choice.

*The cost is verbosity*, and it is the good kind: a signature that says `uint16_t`
cannot be misread on a machine where `int` happens to be 32 bits.

### 13.8 Warnings, and what `-Wconversion` costs

The flag set is fixed. **All but two of these are inherited rather than designed
here** — they come from the previous repository's `firmware/Makefile`, where they
built and ran on this core, and carrying them over is evidence instead of
preference. Saying which is which matters: a set that arrived from somewhere else
and is presented as a decision is the same fault §12.7 describes, with less at
stake.

```text
-std=c99 -O2 -ffreestanding -fno-builtin -nostdinc
-Wall -Wextra -Werror -Wconversion -Wshadow -Wundef -Wpointer-arith
-ffunction-sections -fdata-sections -fno-common
-fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables
-fwrapv -fno-strict-aliasing
```

**The two that are new were added deliberately**, and each closes a class of
undefined behaviour rather than buying speed:

- **`-fwrapv`** — signed overflow becomes defined wrapping instead of undefined
  behaviour, which is exactly what fixed-point audio arithmetic relies on (§11.4).
- **`-fno-strict-aliasing`** — no optimisation that assumes two pointers of
  different types never overlap.

Both cost a few percent in loops the compiler would otherwise have handled more
aggressively, and both are bought anyway: on this machine C's real weakness is
undefined behaviour, and a flag is a cheaper cure than a different language.

`-Werror` is not negotiable: a warning that does not stop a build is a warning
somebody will read after the fact. **`-Wconversion` is the expensive one** next to
16-bit audio arithmetic, where every widening and every scaling is technically a
conversion. The answer is explicit casts at the point of intent.

And the trap to watch: the moment one file needs `-Wno-conversion`, that file has
become a place where a narrowing bug can live. One exception is a smell; two is a
design problem in that module.

**A second pass runs `clang --analyze`** over the same sources — the
path-sensitive checker, which finds the null dereference on the fifth branch that
a warning set never sees. It is a separate pass because it analyses rather than
compiles, and it is part of the build rather than a habit. This one is inherited
too: the previous repository already pointed it at these sources, and it already
carried the two exemptions that matter — vendored decoders are not ours to change,
and donor hardware glue is register poking whose values only a device can
confirm.

### 13.9 What the build checks, every time

| Check | Refuses |
|---|---|
| Include allow-list | a layer reaching past the one below it (§12.2) |
| No soft-float helpers in the map | floating point in any image (§11.4) |
| Which objects call a divide helper | a divide inside a decoder (§11.4) |
| The bootloader's size | a loaded payload over MOVE's 96,256 bytes (§1.4) |
| A header for every `.c`, and one only | a module without a public contract (§13.14) |
| Two headers with one name under `shared/` | a second implementation of one module (§3.1.2) |

**These are Make targets, not a review checklist.** A rule that is only in this
document is a rule that will be broken by someone who has not read it.

### 13.10 The one number that is already measured

The firmware verifies exactly one ed25519 signature at boot (§10.6). On this
toolchain and this core, that costs:

| Section | Bytes |
|---|---|
| `.text` — verify, the field arithmetic, SHA-512 | 7,568 |
| `.rodata` — the tables | 1,408 |
| **Total** | **8,976** |

From 555 lines of C, which is **9% of MOVE's 96,256-byte payload ceiling**. So
the cryptography is affordable, and it is affordable without a clever trick: it
is a small, unoptimised, well-understood implementation.

**It is not constant-time, and that is a decision rather than a property.** The
signature being checked is our own firmware's, presented by a device the attacker
already controls; a timing attack on this verification buys nothing that flashing
the device does not buy more cheaply. The cost is speed, which is irrelevant for
one check at boot. It is written down because a trade somebody chose and an
omission somebody finds look identical in source code.

### 13.11 The toolchain, pinned

**One compiler: `arm-elf-eabi-gcc 9.5.0`,** the Rockbox build, with
`-mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft`.

It is pinned because every size in this document — MOVE's 96,256-byte payload
ceiling, the 129,024-byte whole window, the reference image sizes of §1.4, the
8,976 bytes above — was measured with it, and a different compiler makes all of
those numbers comparisons with nothing.

**The build records the compiler's identity and refuses a different one.** Moving
is allowed and is an event: a new pin, a fresh set of sizes, and a note in this
section of what changed. What is not allowed is a developer's local compiler
quietly producing an image nobody else can reproduce.

### 13.12 The build system

**One hand-written Makefile per program, no generator.**

*The cost is real:* Make is terse, the dependency handling is manual, and a
generator would write it better. The reason is the same one that produced §12.17:
a build you cannot read is a build you cannot audit, and this project's method is
auditability. Every check in §13.9 is a target here, so a plain `make` runs them.

### 13.13 Host tooling

**Python 3, standard library only.** Images, font atlases, key handling, the
checks, and the evidence collectors. Shell only as glue between them. No
third-party packages, and no network access during a build.

This is not new: the previous repository already generated its font atlas and its
HFS+ comparison table in Python, and both scripts are the kind §16 carries over.

### 13.14 Module conventions

- **One `.c` file with exactly one public header of the same name.** The header
  declares only what another module may call; everything else is `static`.
- **No mutable global state outside the core.** A module that needs memory is
  given it (§12.10).
- **snake_case**, with a module prefix that §15 will fix.
- **Every public function documents the errors it can actually return** — not the
  enumeration, the subset.

*The cost is more headers than a C programmer usually writes*, and it is what makes
§12.2's allow-list checkable at all: there has to be a file that states the
contract before a check can verify the contract.

### 13.15 What this section hands to the rest

- **§14, the tests these rules need:** that the no-float and divide checks actually
  fail when they should, that every module's header is complete, and that the
  pinned toolchain reproduces a byte-identical image.
- **§15, the symbol prefix**, which cannot be chosen before the name is.
- **No ledger of refusals:** C++ and Rust are argued in §13.3 and recorded in the
  forbids block above, which is where §17 would have repeated them.
- **§16, the Python tools** and the compiler pin, which are the easiest things in
  this document to carry over and the two whose absence would be felt first.

**Status: `SETTLED`**

**What it costs.** One language with no runtime, which means every structure the
upper layers want has to be built by hand. No recursion, so the corresponding
walks are written with explicit stacks. `-Wconversion` with `-Werror`, so every
intentional narrowing is a cast that has to be argued for. A hand-written build.
A pinned compiler, which means security fixes and new optimisations arrive as a
deliberate event rather than a download, and two flags that give up a few percent
of the optimiser's freedom so that two classes of undefined behaviour cannot
reach an image. And a verification that is not
constant-time, which is right here and would be wrong somewhere else.

**What it forbids.** No second language on the device. No recursion. No VLAs, no
allocator, no unbounded string functions, no type punning through a union, no
`goto` beyond a forward error exit, and no implicit narrowing. No floating point
in any image. No divide inside a decoder. No assembly outside the closed list. No
generated build. No third-party package and no network during a build. And no
compiler other than the pinned one.

## 14. Verification

Every other section in this document fails by being wrong. This one fails by
becoming a second industry.

The previous repository is the cautionary case: a device matrix, a verification
checklist, a validation scorecard, a state file, a handoff file, a dated log, and
164 task numbers to tie them together — and at the end of it, less certainty about
the device than the number of documents suggests. So almost every rule below is a
rule about *omitting* something.

### 14.1 What belongs on this page

What counts as evidence, what a `SETTLED` mark means, who is allowed to give one,
the two words that may never be confused, the device matrix, the closed list of
suites, and where all of it lives.

Not on this page: the tests themselves (§14.9 names them, the sections that own
each promise define them), and any second document (§14.13).

### 14.2 What evidence is

**A number, the sentence that says how it was obtained, and a command that produces
it again.** That is the whole format. No ticket, no identifier to cross-reference,
nothing to look up somewhere else.

The exemplar is already in this document (§13.10):

> `.text` 7,568 · `.rodata` 1,408 · **total 8,976** — from
> `arm-elf-eabi-size build/firmware/bootloader/ed25519.o`, pinned toolchain
> (§13.11).

A reader can check that sentence in under a minute. That is the bar, and it is a
higher bar than it looks: **an estimate may not appear as a number.** If it is not
measured, it is written as a range, a bound, or the word unknown.

### 14.3 What `SETTLED` means

Three conditions, all of them:

1. **Every number has a status** — derived, computed, measured or provisional
   (§12.8) — and every measured one names its measurement.
2. **Every promise a test can check names its test.** A promise no test can check
   says so and says why.
3. **No other section contradicts it.**

And it is **reversible**. A settled section that later fails a test is reopened in
the same commit that reports the failure — not in a follow-up, and not by
weakening the test until it passes.

### 14.4 Who closes a section

**The owner closes a section. The agent proposes.**

Two obligations come with that, and both exist because of this document's own
history:

- **A section may not be closed while a question inside it is unanswered.** §13 was
  marked settled with an open flag question in §13.8; that is exactly the fault
  this rule forbids.
- **An agent that filled something in itself says which parts.** If a section
  contains an inheritance presented as a decision, or a judgement the owner never
  made, the closing message names it — §13's flag set, its analyser pass and its
  non-constant-time trade were all caught that way, after the fact.

### 14.5 Two words, never confused

| Word | Means |
|---|---|
| **tested** | a suite ran, on a Mac, against the fake HAL or a host build |
| **run** | a device did it, and the row in §14.6 names the image hash |

A claim that needs a run and has only been tested says so in its own sentence. This
is the single most common way a firmware project overstates itself, and the fix is
one word.

### 14.6 The device matrix

One table, in this document, four columns:

| Board | Image hash | What was done | What was seen |
|---|---|---|---|
| 6G | `841acc3bf1c07306b6f97be6e268e34468463675c93c90be619b1da8adfc1349` (0.2.0); `9568c0edb5e62b72dd804c1312b471854d79495ae3fb0ef8b77c974ece8379ce` (0.1.1); `019182d68defdeb50208ca6e284e5bb17082abb75e8e2a1e18e98060d67aa3b8` (0.1.0) | First Install & 0.2.0 update via `DenPod.app` (release key `0x3584`), DFU bootloader flash (`--bl-inst`), firmware boot, HFS+ sync, Listening modes, Charge Hold, games and repair smoke check | Booted into DenPod 0.2.0 (previously 0.1.1 / 0.1.0), preserved Journaled HFS+ music volume, owner-verified bootloader and firmware run on physical hardware; remaining detailed bench measurements stay in §14.7 |
| 7G | — | Owner feedback, image hash unknown | Overall behaviour close to 6G. Awaiting a recorded run |

**Two rows, one image.** §1.2 says the S5L8702 is shared by every Classic variant
from 6G to 7G, so a second row is a second device and not a second firmware. The
owner also reports successful interrupted-sync recovery, USB and volume tests,
partial preference testing (about 75%) and a visible flash at handoff.
These observations predate revision 65 and carry no new image hash.

**A fourth-generation iPod gets no row, ever.** It is a different machine from a
different vendor's chip; supporting it would be a second project with a second §1,
not a port of this one. Writing that down once, here, is cheaper than rediscovering
it every time a cheap device turns up.

### 14.7 When there is no device on the bench

On 2026-12-21 the SD card settled the 04/11/F8 diagnosis. The 0xDF
failure log contained three step-4 key refusals (9, bands A8/B0/B8)
before no-image (11). The read-only inspector found boot headers at
8 and 9 MiB. Both slot-A payloads verified with the development public
key 0x64B1 and failed with release key 0x3584. Both contained 0.1.0.
The app's 0.1.2 bootloader contained the release key. The 0.1.1-sized
update staged on HFS+ also carried the development key. No evidence
identifies the exact bootloader bytes in NOR.

The owner authorised a targeted repair. Two reads of the first 194 MiB
agreed (SHA-256 `988e02dc1aaaa5b04b50491c498e36d62c670f833a3d57249d78761a44277aff`).
After unmount, `fsck_hfs -q` and `fsck_hfs -fn` reported a clean volume.
The first slot received the public 0.1.1 payload and signed manifest,
followed by one trying state at generation 865. The reread matched
the rehearsed prefix (SHA-256 `0920e3b34c79099dcbf9e36e8e6e8ad3556097e9dd06e79046dcfa1ad4c842d5`).
The second header, log and music volume were outside the writes.
A physical boot and promotion are still to be checked.

On 2026-12-21 the owner requested the Fix-1 bootloader as a separate
download and in the Mac app. Build 5 (cask 0.1.2.2) supersedes build 4.
Two separate BOOT_BUILD directories with make -f mk/boot.mk boot-image
DEN_RELEASE=1 DEN_KEY_DIR=keys/release and boot-checks produced the
same SHA-256 as bytes 36–67 of the published manifest,
`db6d3a098a6dd70c959299cd33471d96dbb0fa9a0be15f608c135685c0f194ff`.
The exception covers only this digest on a live main dispatch for
v0.1.2-fix.1. A device run remains pending. The signed tag stays at
4a5b448. The rebuild uses the packaging commit on main.

The initial Fix-1 keeps the three-number protocol version 0.1.2, Mac build 4,
tag v0.1.2-fix.1 and cask version 0.1.2.1. Service entry after no-image
requires stable VBUS for 100 ms within 15 s, with a one-second grace
period after the power-off request (chosen bounds in den_boot_refuse.h
and bootloader/main.c). This bootloader is pending hardware validation.

The host case `refusal_without_spare` in `make boot-modules-host` reproduces
the same 04/11/F8 result with a confirmed image whose bytes changed and
with a trying image that never recorded promotion. An attempt can be
counted before the firmware runs. Once failure is recorded, repeated
no-image decisions leave the other state copy intact. Service Mode waits
for 100 ms of absent VBUS before exiting (chosen debounce interval,
`case_service_vbus` in `make boot-test`). Check unplug and PMU errors on
hardware, including while the host is enumerating.

`make tools-inspect-boot` builds `build/tools/den_inspect_boot`. Give it a
whole-card backup or a buffered disk path. It opens read-only, scans the
first 272 MiB (chosen to cover the known Apple prefixes and record offset),
checks both state copies and verifies recorded firmware with the release
key. It reads failure records from the 0xDF partition in either MBR unit.
The public 0.1.1 and 0.1.2 partition files passed this check after comparison
with their release SHA256SUMS.txt. Neither result identifies the bytes on
the owner's card. No firmware is executed and no HFS+ volume is repaired.

The 2026-12-19 photograph reads step 4, refusal 11, band 0xF8.
Slot zero was failed after three recorded attempts and slot one was empty.
The owner reports 0.1.1 firmware after a DFU update from the 0.1.2 app.
The photograph identifies neither the payload nor why promotion failed.
No device hash has been established. The Mac reported 0xE00002C7 before
the SCSI unlock command. The new USB control request needs a bootloader
that implements it. Check physical confirmation, failure and reset,
macOS write protection after re-probe, and battery shutdown on no image
on hardware. Verify recovery against a backup before any device write.

Revision 81 from 83fb049 with navigation changes produced 642,048 bytes
with `make firmware-image` and GCC 9.5.0. The host router suite exercises
a bottom-right playlist tile reversing at mid-travel, focus interruption
across timer wrap, and Vinyl pause and resume. The gallery waits for the
new transitions and compares against the same 38 pixel references. Device
frame intervals, playback headroom and power draw remain unmeasured.

Revision 80 from 7bf4432 with the motion changes produced 632,984 bytes
with `make firmware-image` and GCC 9.5.0. Host tests check three letter
heights, interruption of a Sleeve transition, queue cancellation and
replay on all five games without modifying the router. Physical frame
pacing, audio headroom and power draw remain unmeasured.

Revision 79 host build from 44b33e8 with the motion changes, using
`make firmware-image` and GCC 9.5.0, produced 631,616 bytes. The host
simulator test checks that at least ten frames change over fifteen samples
with audio throttled. The router test reverses album travel after 90 ms.
Physical frame pacing, audio headroom and power draw remain unmeasured.

Revision 78 host build with `make firmware-image` and GCC 9.5.0 produced
624,672 bytes. Physical display timing and power draw remain unknown.

Host evidence for revision 88 from `make -f mk/firmware.mk firmware-sim && make test && make checks`, `measure_library_scale`, `measure_index_io` and `tools/fuzz/run_fuzz.py` with GCC 9.5.0 for device images and the host compiler for fixtures (`tested`, not `run` on hardware):
- **Images & budgets:** reproducible bootloader `68,360` bytes (`sha256 4f81f1f39b09ccbab943f73bd09a749cf8ee5776cec85c2a9e3ba4b091f79f94`, stack lower bound `5,488 / 16,384` B, `33.5%`); reproducible firmware `744,704` bytes (`sha256 649ae56186c5c49449bd0a4806335bb50f364f7734704913288e5b7afa48b779`, `firmware.elf` `924,352` B <= `8,388,608` B, stack lower bound `10,148 / 65,536` B, `15.5%`); zero warnings and zero float/divide/allocator symbols across all device objects; `gates: 0 known, 0 new`; `38/38` gallery frames byte-identical; QEMU ARM926EJ-S PASS (`15/15` subsystems + strict alignment trap).
- **200,000-track scale (`measure_library_scale`, 33.95 MiB index, 3 runs):** `open_index` `122–177` µs (Rev 77: `415` µs, `2.3–3.4×` faster), `173` callback reads (`701,144` bytes; Rev 77: `537` reads, `3.1×` fewer; `5,474` cache hits / `171` misses), `sizeof(den_library_bridge)` `4,991,408` bytes, slowest of `132` browse passes `167–214` µs (`53–55` µs average; Rev 77: `474` µs, `2.2–2.8×` faster). `measure_index_io` (10,000 tracks): open + A–Z ladder `6` reads / `34` sectors, 32-row window `3` reads / `24` sectors, 120-hash batch merge `5` reads / `39` sectors.
- **ASan+UBSan fuzz campaign (`15` targets, `100,000 × 3` seeds = `4,500,000` iterations):** added `settings` (`DNST`), `dnmc` (`DNMC`), and `lyrics` (`LRC` + UTF-8 wrapping); two pre-existing signed-overflow UBSan findings in `den_flac.c` and `den_mp3.c` were fixed with unsigned wrapping, verified bit-exact across all corpora, and re-fuzzed (`600,000` additional iterations, `0` crashes / `0` UBSan across all `15/15` targets).
- **Host & companion suites:** `257` UI cases (`22` suites incl. Solitaire, Minesweeper, Othello, Snake, Connect Four, Tetris, Cover Memory — 12 games total), `121` audio cases (incl. integer Q16.16 playback speed), `332+` firmware cases (`16` suites incl. all `31` screens in `full_screen_pass`), `1,506` Swift tests (`997` Companion + `509` App, `0` failures, `0` skips incl. `10/10` `SimulatorBridgeTests`, `0` warnings).

Host evidence for revision 77 from `make -j5 -f mk/firmware.mk firmware-sim firmware-image firmware-measure`
with GCC 9.5.0 for the image and the host compiler for the fixture. The image
was 608,312 bytes. The 200,000-track fixture opened in 415 µs with 537 reads
(621,544 bytes). The library bridge occupied 4,856,608 bytes. The slowest of
132 browse passes took 474 µs. Device timing remains unknown.

A device exists, and it is not always available — which is the ordinary case, not
the exceptional one. So the rule is not about pessimism:

**Everything that needs a run is `unproven` until it has one, and this document says
which items those are.** At this moment:

| Waiting for a device | Where it is promised |
|---|---|
| Frame pacing, playback continuity, wheel latency and battery cost during repeated transitions, charging and transfer | §5.4, §6, §11 |
| First Install from welcome to DFU and boot, retry after a failed eject, and both guided repair backup choices | §7.2, §8.7–8.8 |
| Warm handoff at different saved brightness levels, confirmation after promotion and silence on the next boot | §10.5, §10.7 |
| Home preview power draw, scrolling titles during playback, Extra's history persistence and grouped settings on the panel | §4.1–4.7 |
| Sonic DNA sync time, waveform alignment across track changes, live peaks without a profile and Sleeve contrast on the panel | §4.4, §9.10 |
| Wheel re-touch and Hold release, paused disk standby, battery draw and the revised playing screen on the panel | §4.4, §6, §10.7 |
| The buffer's number of seconds | §11.7 |
| The measured volume ladder | §11.10 |
| The 44.1/48 kHz clock switch and the 32 kHz 8 MHz-MCLK switch, and whether either clicks | §11.5 |
| The slice deadline, and the 33 ms rule under load | §11.13, §6.7 |
| 300 ms, 2 s and 100 ms | §10.7 |
| The codec's undocumented registers | §11.16, §12.5 |
| The memory map's real numbers | §12.8 |
| `fsck_hfs` after the two crash cases | §14.8 |
| The 7G row | §14.6 |
| The counter across the bootloader's jump | §10.8 |
| The PWRCON base and gate polarity (0x3C500048, set-bit masks off) | §12.3, the clock module |
| 750 ms Menu hold, 4 ms input slice, and the `board/6g` hardware wheel reader | §6.6, §12.3, `firmware/den_app.c` |
| Bootloader ATA PIO timing, board id, and the 300 ms cold-start overlap | §10.3, §10.6, `bootloader/den_boot_disk.c` |
| Smart shuffling's cost on a device, against the 33 ms rule | §4.7, §11.13 |
| The unified sleep timer from 10 to 120 minutes in tens and End of album, its persisted choice across a power cycle, and its companion byte-32 import | §4.1, §6.6 |
| The 14-row Settings list, the six player combinations after sync and reboot, the battery icon rule (list/header only) and 2048/Sudoku buttons and animation timing | §4.4, §4.7 |
| All five games across a power cycle, chess readability and directional buttons, five-second clips and queue restoration on real files, and Timeline after a library sync | §4.1, §4.3 |
| ReplayGain tags past 64 KiB and lyrics at the 96-line / 96-byte / 8 KiB caps from real files on the device | §4.4, §11.12 |
| The companion's 2026-12-14/15 connected flows — library browse/removal, storage breakdown, safe eject, playlists/M3U, podcast refresh/OPML/bulk download, menu bar extra, drag/drop and folder import, sync cancel and parallel conversion, local preferences and cover cache | §7.3, §7.5, §7.6, §7.7 |
| The cost of probing both MBR readings on a real 6G — the state log and the HFS+ headers are read at both candidate bases before either is believed | §9.2 |
| The state window on a 512-byte-unit (diskutil-made) disk, seen on a device: the host suite proves the selection and QEMU's screen proves the music window, but the state partition's absence is silent on screen | §9.2 |
| Option A on-device A/B firmware staging from `/.denpod/update.denpod` (Slot 0↔1 switch, promotion, and 3-boot rollback) | §9.1, §10.5, `firmware/den_update.c` |
| Service Mode `UNIT ATTENTION` (`06/28/00`) unlock/relock re-probe and 4 KiB-aligned `install-firmware` write + read-back on macOS | §7.9, `shared/services/storage/den_msc.c`, `companion/Sources/DenPodHelper/FirmwareImageWriter.swift` |
| `E-08` dirty HFS+ journal replay (`diskutil repairVolume` / `fsck_hfs -fy` fallback), post-repair clean unmount, and safe eject over Sync Mode USB | §8.7, §9.12, `companion/Sources/DenPodHelper/main.swift` |
| End-to-end DFU bootloader flash via `DenPod.app` bundled `mks5lboot --bl-inst` on a physical 6G/7G (`0x05AC:0x1223`) | §7.8, §10.2, `tools/mks5lboot/`, `companion/Sources/DenPodHelper/PrivilegedCommand.swift` |
| S5L8702 3-tier CPU/voltage scaling (216/108/54 MHz at 1.1V/1.0V), Timer F/VIC0 WFI idle, panel sleep, and PMU `GOSTDBY` current draw across a 7-day (14 h playback + 154 h standby) battery run | §6.9, §11.7, `shared/board/6g/den_board_6g.c`, `firmware/den_app.c` |
| 32 MiB DRAM prefetch ring (4 MiB low / 28 MiB high), 16-segment gapless lookahead, 4,096-frame I2S DMA, and ATA `STANDBY IMMEDIATE` (`0xE0`) spin-up latency without audio underrun on spinning HDD and flash-modded 6G/7G | §11.7, §11.11, `firmware/den_playback_bridge.c`, `firmware/den_storage.c` |
| Adjustable 6-level volume limit (`Off/80%/60%/70%/85%/90%`), 32–36 ms integer clickless pause/resume/skip ramps, and Q16.16 integer playback speed (`0.85×–1.5×`) audible quality and clock accuracy on real DAC output | §11.5, §11.10, `shared/services/audio/den_audio_speed.c`, `firmware/den_playback_audio.c` |
| On-the-Go playlist persistence (`DEN_PREFS_TYPE_OTG = 10`) across power cycles and round-trip import into `DenPod.app` as Playlist/Mixtape, plus Solitaire, Minesweeper, Othello, Snake, Connect Four, Tetris and Album Cover Memory playability, timer ticks, library cover deck binding and save persistence on physical hardware | §4.1, §9.5, `firmware/den_prefs_otg.c`, `shared/ui/den_ui_solitaire.c`, `shared/ui/den_ui_minesweeper.c`, `shared/ui/den_ui_othello.c`, `shared/ui/den_ui_snake.c`, `shared/ui/den_ui_connect4.c`, `shared/ui/den_ui_tetris.c`, `shared/ui/den_ui_memory.c` |
| Index v1.1 (`DEN_INDEX_HEADER_FLAG_DIRS`) 200,000-track open latency, 4 MiB 4-way cache hit rate, and sliding-window scrolling throughput on physical hardware | §9.1, §10.9, `shared/formats/index/den_index.c`, `firmware/den_library_bridge.c` |
| The chosen 500 ms Service Mode Centre hold, 100 ms ADC deadline and independent 20,000-poll backstop, including real PMU error and release behaviour; none is a hardware measurement | §8.6, §10.9, `bootloader/den_boot_service.c`, `shared/board/6g/den_board_6g.c` |
| SM1 gate 4's identity and the MMU table's residency before any gate-off, the I2C read STOP-versus-repeated-start requirement, and `den_hw_wait_us` calibration with the pinned compiler on device | §10.6, §12.3, `shared/hal/den_clock.h`, `shared/hal/den_i2c.c`, `shared/hal/den_hw_device.c` |
| Deferred SET_ADDRESS enumeration, LCD DMA ACTIVE draining after timeout/bus error without source-buffer reuse, and ATA power-delay behaviour with a slow or frozen clock | §10.9, §12.12, `shared/hal/den_usb.c`, `shared/hal/den_lcd.c`, `shared/hal/den_ata_6g.c` |

That table is the honest state of the project, and it is more useful than a
scorecard. **It shrinks by measurement and grows by ambition**, and a row leaves it
only when §14.6 has a matching row.

### 14.8 The crash matrix shrank

The previous design needed a power cut at every boundary of a transaction engine.
**This one does not, because §9.4 makes the music volume write-once** — the device
has no metadata writer to corrupt.

What is left is small enough to test properly:

1. **The append-only state log** — a cut during an append, and during compaction.
   Both must leave a log that reads back with its CRC intact up to the last whole
   record.
2. **The boot-state promotion** — a cut between `trying` and `good`. This is the one
   case where a power cut changes whether the device boots at all (§10.6).

**This is a simplification and it is recorded as one.** A smaller surface tested
properly is worth more than a large one sampled at the boundaries somebody
remembered.

### 14.9 The suites

A closed list. Adding one is a change here, not a new file:

| Suite | What it proves |
|---|---|
| Unit tests per module, on the host | the arithmetic and the parsers, without hardware |
| The fake-HAL integration pass | the layers cooperate in the order §12.2 fixes |
| The six build checks (§13.9) | layers per root, no float, no divide in a decoder, size, one header, one name per module under `shared/` |
| The reproducible build (§14.11) | the pinned toolchain produces the same bytes |
| Audio: bit-exact | §11.2's claim, with processing bypassed |
| Audio: the chain over all six | §11.2's composition proof, §11.8's seam and the measured slice bound |
| Audio: gapless, six formats | §11.8, including the honest silence where timing is absent |
| Audio: the volume ladder | §11.10's table, measured |
| Audio: the clipping proof | §11.11, every preset at its extreme |
| Audio: the slice deadline | §11.13, worst case measured in slices |
| Disk: the HFS+ reader | against images macOS created, and the malformed ones |
| Disk: `fsck_hfs` | zero repairs after each case of §14.8 |
| Boot: verification | a corrupt image, a wrong board, a truncated image, a wrong key |
| Screens: a full pass | every screen and decoder, with no missed yield (§12.11) |
| The watchdog | that it reports the part that failed to yield |

### 14.10 Performance claims

33 ms, 300 ms, 2 s, 100 ms — the four numbers the design leans on. Each is
**measured by a named counter compiled into a debug build**, never estimated, and
the number appears next to the promise that depends on it.

A performance claim without a counter behind it is an opinion with a unit
attached, and it is exactly the kind of number §12.7 describes arriving from
nowhere.

### 14.11 The reproducible build

**The pinned toolchain produces a byte-identical image**, and that is a test rather
than a habit: build twice, compare hashes.

Measured on 2026-11-27: `make -f mk/tools.mk tools-repro` builds the image twice
and compares it as bytes — sha256
`0f4e38a1fe831df21d342c38552898d14028a5512dfcaeb5e766b26d4da224a8`, 712 bytes.
The hash is the day's evidence, not the claim: it changes with the image, and the
comparison does not.

Measured again on 2026-11-28, after the error vocabulary became one and
`bootloader/main.c` moved with it: the same 712 bytes, sha256
`26f1218344be185d00ce55d2936619b182c7d2da230bc72cc35ef3f241a3e7f0`. Still twice,
still compared as bytes, still reproducible.

Measured once more on 2026-11-28, after the timer's software flag went and the
image lost forty-four bytes: **648 bytes**, sha256
`9525a7567db04e6bb3a8c5c5140345b848385093593afc0bdb1d131eb222219e`, 128,384
spare. Still twice, still bytes, still reproducible — and the ceiling grows
calmer, not tighter.

Measured again on 2026-11-28, after the clock gate became one module and the
image linked it: **712 bytes**, sha256
`967ce14e66d98d37993dd0c7e2e6f5c7f61197dcb0f5fd03a7e6d5dc2625f496`, 128,320
spare — and 95,552 bytes of the 96,256-byte MOVE window still free, which is
the number the linker now asserts and prints.

Measured on 2026-12-08 at `b57656e`: `make -f mk/tools.mk tools-repro` builds
both images twice from clean directories with `arm-elf-eabi-gcc 9.5.0` and
compares each pair byte for byte — `bootloader-ipod6g.ipod` is **61,536 bytes**,
sha256 `1c9249cb2f1c2769d56248f33c53da48898df3690eb86ffe18630236a6a1a39d`
(61,532 linked bytes with 34,724 spare in `MOVE`; 61,528 payload bytes with
67,496 spare against the whole 129,024-byte window, not the MOVE payload
ceiling), and `firmware.bin` at `0x08000000` is
**487,604 bytes**, sha256
`f8e666ae2bdde09de38065f6aab9e543dce5b9e4a1a7a3d6f792dad81a8f3cf7` (7,901,004
spare under `DEN_IMAGE_MAX_BYTES`).

Measured again on 2026-12-08 at `7b52a5d` (after 64-slot index cache, §15.7 About
row with embedded `DEN_BUILD_HASH`, and backlight brightness persistence): both
images stay byte-identical across clean two-directory builds —
`bootloader-ipod6g.ipod` unchanged at **61,536 bytes**, sha256
`1c9249cb2f1c2769d56248f33c53da48898df3690eb86ffe18630236a6a1a39d`, and
`firmware.bin` at **489,484 bytes**, sha256
`77f524068d448133707381fd1a47380efabd3948b4993512049a888074d10407` (`7,899,124`
spare under `DEN_IMAGE_MAX_BYTES`; because `firmware.bin` embeds the commit's
7-character build hash per §15.7, clean rebuilds at subsequent commits produce a
matching per-commit SHA-256 while remaining byte-identical within that commit).

Without it, every size in this document is a size somebody once saw, and §14.6's
image hashes mean nothing because two people would produce two different ones.

### 14.12 What is not evidence

- "It boots."
- "It looks fine."
- "The link succeeded."
- "It compiles."
- A screenshot.
- A log with no hash beside it.
- A test that passes because its assertion was weakened until it did.

The list is short on purpose. Every item on it has been offered as proof on a
firmware project somewhere, and the last one is the only dishonest one.

### 14.13 Where evidence lives

**Next to the claim, in this file.** One document, one revision line, one device
matrix, one list of suites.

That is a refusal of five things the previous repository had: a dated log, a handoff
file, a state file, a separate device matrix, and a numbering system for work items.
Each was individually reasonable. Together they meant nobody could answer "is this
true?" without reading four files, and the answer drifted out of date in all four.

**This is the most expensive rule in the document to keep**, because a second file
is always locally convenient. The counter-argument is that a claim and its evidence
in different files is how a project ends up with 33,222 lines of documentation and
an unproven device.

### 14.14 How the document stays honest as it changes

- **An invalidated measurement is marked invalid in the same commit** that
  invalidates it — a new toolchain (§13.11), a changed design, a run that
  contradicts the text.
- **The revision line at the top goes up** with every change, and it is the only
  count this project keeps of its own progress.
- **A promise removed by a later section is removed, not left standing.** §2.6
  permits an equaliser; if §11.11 were ever dropped, §2.6 would have to change in
  the same commit.

### 14.15 The appendices, and why there are none

Both were planned and neither is written, because each would have broken a rule
this section already sets:

- **A playground** holds ideas that are not decisions. That is a page which grows
  without ever facing a test, and a document that forbids a second file for claims
  should not open one for non-claims. The ideas were used instead: proposed, then
  accepted or refused — which is where §15.13's eleven names came from, and where
  they were refused twice so nobody has to do it again.
- **An index of open questions** duplicates what is already visible where it
  blocks. A question that blocks a section stays in that section (§3.9, §12.8,
  §15.12) and a question that blocks nothing is recorded in the section it belongs
  to and marked as not blocking.

**The refusals are recorded the same way** — in the forbids block of the section
that made them — which is why §17 was rejected as well. This document has one
place for a decision, one place for a refusal and one place for a question, and
they are all inside the section that owns them.

### 14.16 What this section hands to the rest

- **§11 and §12, a way to close their open numbers:** every entry in §14.7 has an
  owner and a suite, so an afternoon with a device converts several `unproven`
  items into measured ones.
- **§15, a naming rule:** the revision line, the image hash and the device matrix
  all need the product to have a name before their fields are final.
- **§16, the Python evidence tools** — but only those that produce a number, not
  those that produce a report.
- **And no §17:** the scorecard, the checklist and the task tracker are refused in
  §14.13 and in the forbids block above, so a separate list would say it twice.

**Status: `SETTLED`**

**What it costs.** Every claim either carries a measurement or admits it has none,
which is slower than writing a confident sentence. The matrix and the waiting list
have to be maintained by hand. One document means no second place to record
something quickly. And the rule that the owner closes a section puts a person in
the loop on every one of them.

**What it forbids.** No ticket numbers and no work-item identifiers. No second
document: no log, no handoff, no state file, no separate matrix. No scorecard and
no checklist. No estimate written as a number. No `SETTLED` with an unanswered
question inside it. No claim that says *tested* when it means *run*. No
performance number without a counter. And no test weakened to make a section pass.

## 15. Name and identity

The last section that decides rather than proves. Everything in it was waiting on
one word, and the word took longer than the rest of the document together — which
is normal, and is the reason this section is short and every other section is
long.

### 15.1 What belongs on this page

The name, its spelling, the symbol prefix, the names of files and formats, the
version string, what the device says about itself, the slogan and the marks, the
licence, the repository and the app.

Not on this page: the logo's artwork (§5.3's room is the candidate and the design
of it belongs to §5), and the legal clearance (§15.12).

### 15.2 The name

**DenPod.**

A den is the small room a house keeps for being alone in — the room with the good
chair and no television. And *pod* is the device. The two halves of the name are the
two halves of the product: the machine, and the room it shows you.

That is not a coincidence the name was allowed to have. **The room is the only
thing that exists on every screen** — blue when something is wrong, green while it
syncs, blinking red when it is dying, and quietly in the corner the rest of the
time (§5.3, §8.2). A name that says *den* names the thing that is always visible,
and a name that says *pod* names the thing it runs on. The name describes the
product in four letters and needs no explanation afterwards.

And in Dutch a *den* is a pine tree — a wooden room. A pleasant accident, recorded
here so nobody thinks it was missed.

### 15.3 Spelling

| Where | Written as |
|---|---|
| Prose, screens, the wordmark | **DenPod** |
| Files, directories, the repository, code | `denpod` |
| Public symbols | `den_…` (§15.4) |

One casing per place, and no third form. A name that is spelled three ways is
three names, and search does not forgive it.

**The wordmark is set in the serif** (§5.2), because the name is the room and the
room is the museum's half of the design. Machine text — the About row, the version
string — stays in the sans, which is §5's own division applied to the identity.

### 15.4 The symbol prefix

**Every symbol in a public header begins with `den_`.** `den_index_open`,
`den_audio_start`, `den_verify_image`. Static functions carry no prefix.

*The cost is verbosity*, and it buys two things: every cross-layer call is
greppable by product, and a name collision with a vendored decoder's namespace is
structurally impossible rather than vigilantly avoided (§12.5).

### 15.5 Files and formats

| Thing | Name |
|---|---|
| The index on the music volume | `denpod-index` |
| The state partition's log | `denpod-state` |
| A firmware image | `denpod-<board>-<version>.img` |
| The font atlas | `denpod-atlas` |

Named after the product, never after the function, and no extension that
implies a MIME type. A file that looks ordinary is a file that is not opened by
accident.

### 15.6 Versions

**The string is `DenPod 0.0.0`** — name, space, three numbers, nothing else.

Semantic versioning, with the meanings fixed in advance rather than argued about
per release:

- **major** — the boot partition's records or the image format change in a way an
  older companion cannot read.
- **minor** — a feature.
- **patch** — a fix.

The project starts at 0.x, which is semver's own way of saying that nothing is
promised yet. No release names: "Disk Mode" was the previous project's name for a
feature nobody could find again afterwards.

### 15.7 What the device says about itself

Settings → About, one row: **the name, the version, the build hash, the licence.**
Four facts a person can read in two seconds, on the screen §4.7 already reserved.

No splash on boot (§10.7 forbids it), and no second place where the version is
shown: a version that appears twice will disagree with itself eventually.

### 15.8 The slogan and the marks

**The slogan stays as it is:** *Your music, your iPod, your rules, without the
hassle.*

It names Apple's product, and it does so to say what this runs on — which is
nominative use, referring to a thing by its name. What is refused is everything
that would turn a reference into an implication: no Apple logo, no Apple trade
dress, no "iPod" inside the product name, and nothing that suggests approval.

**The logo is ours, and it is the room.** The isometric room of §5.3 is already
the mark — drawn once, dithered once, used at every size from the splash to the
companion's about panel. A product whose logo is its own state indicator never
has to explain the logo.

**The wordmark under it is §5.2's family, at the display cut.** "DenPod" is set in
Playfair — the 2023 variable family, not Playfair Display — instanced at
`opsz 96`, `wght 900`, `wdth 100` and converted to paths, so the README carries no
font file and no fallback. The optical size is taken at the size the lockup
actually sets it, about 84 pixels, and not at the device's 34-pixel display: one
family, two sizes, and the same axis doing the work in both places.

### 15.9 The licence and what comes with it

**GPL-2.0-or-later.** §12.5 settled this before this section existed: the ported
decoders decide it, and pretending otherwise would have made §12.5 a preference.

What comes with it, because a licence without attribution is not the licence:

- **A NOTICE file** naming every vendored decoder, its origin, and its authors.
- **One line on the About row** — "GPL-2.0-or-later", and nothing more; the device
  is not the place for a licence text.
- **No code of conduct and no CLA.** The first was tried and removed before; the
  second buys nothing a project this size needs.

### 15.10 The repository and the app

- The repository is **`denpod`**.
- The app's display name is **DenPod**.
- The bundle identifier is **`org.denpod.Companion`** — `org` rather than `com`,
  because this is not a company. If the owner has a domain of their own, that
  domain takes precedence and this line changes with it.

### 15.11 What the name refuses

- No `i`-prefix, ever, in any casing.
- No "OS", "Player" or "Firmware" as a suffix — the product is not named after its
  category.
- Nothing that implies Apple made it, endorses it, or was consulted.
- No music format, codec or typeface in the name.
- And no third spelling: **DenPod**, `denpod`, and nothing else.

### 15.12 The one thing this section cannot settle

The clearance. On 2026-11-25 a web search for the name found:

- **`getdenpod.com` and `denpods.com`** — an active fall-detection product for the
  home, consumer hardware.
- **"Denpod O"** — a pharmaceutical tablet sold in India.
- **Apple's documented pursuit of "pod" names** (2009, reported by WIRED) — a
  history that applies to any name ending in *pod*, this one included.

The reading is that the collision sits in an unrelated field (care hardware, not
music firmware), that this project is open-source and non-commercial, and that
identical names in unrelated fields coexist routinely. **The clearance itself is a
legal act and belongs to the owner**, and it stays open here until it is done. It
blocks publication, not code — and it is written down here so that nobody finds it
out later by accident.

**Owner decision (2026-12-14):** the owner reviewed the unrelated-domain
collisions above and the non-commercial open-source scope of the project and
approved public release of `DenPod 0.1` (`v0.1.0`) under the name **DenPod**.

### 15.13 Names considered and refused

The name took longer than any other decision in this document. These are the ones
that came close enough to be worth refusing twice, and they are recorded because
somebody will propose one of them again.

| Name | Why it did not become the name |
|---|---|
| Helikon | the previous project's name, and with it the previous project's history |
| Salon | the name of a hotel |
| Kamer | Dutch on its own, and too plain for the English side |
| Vitrine | a museum case, not a player |
| Rotapod | *rot* is the first thing an English reader sees |
| Isopod | a real word and the closest of all, but it names an animal |
| Croonpod | Roon's neighbour, and Roon is not ours to stand beside |
| Larkpod | proposed and refused on the owner's ear |
| Waxpod | proposed and refused on the owner's ear |
| Headroom | an inherited audio word, and about margin rather than music |
| Encore | says the revival exactly, and is used by everybody |

Two more reached the table and lost on a collision rather than on taste:
**Roonpod**, because Roon is Roon Labs' trademark, and **Reprise**, because a
record label is the worst possible place for a music product to collide.

**The five refused on the ear are not a weaker record than the six with a reason.**
The name is the one decision in this document that no test can settle (§14.3), so
the ear *is* the evidence — and pretending otherwise would have produced a table of
invented justifications.

### 15.14 What this section hands to the rest

- **§14, the matrix and the waiting list get their names:** the image files are
  `denpod-<board>-<version>.img`, and the hashes in §14.6 name real files now.
- **§16, one instruction:** the Python tools carry the `denpod` names into
  everything they build, and the prefix `den_` lands in the headers as they are
  carried over.
- **§15.13 is where the names ended up**, because §17 was rejected: the refusals of
  §15.11 and the eleven names live here now, and this line is the only place in the
  document that points at a section that does not exist and says why.
- **§2, one clarification:** the slogan is settled here, and §2.7's trademark note
  now points at a decision instead of a promise.

**Status: `SETTLED`**

**What it costs.** A name with a collision in an unrelated field, recorded openly
with the search that found it. A licence that was decided by dependency rather
than preference. A prefix on every public symbol, which makes the headers longer.
And a clearance that has to be done by the owner before anything is published,
which is the one thing this section cannot do for them.

**What it forbids.** No `i`-prefix, no category suffix, no Apple implication, no
codec or typeface in the name. No third spelling. No release names. No second place
where a version appears. No code of conduct, no CLA, and no logo that is not the
room.

## 16. Carried over

The previous repository is 121 files and 81,000 lines of firmware and bootloader,
106 files and 38,775 lines of tests, and 35 files and 33,222 lines of
documentation. This section decides, item by item, what crosses into DenPod —
measured, never estimated, because the last project's most expensive mistake was a
number that read like a measurement and was a budget (§12.7).

### 16.1 What belongs on this page

The inventory, the three levels at which something can be carried, one decision per
area with its line count, and one thing §16 adds back to an earlier section because
the earlier section left it unsaid.

Not on this page: the licence (settled by §12.5), the names (settled by §15), and
the tests that prove any of it (§14.9).

### 16.2 The inventory

Measured on 2026-11-25 with `find … -name '*.c' -o -name '*.h' -o -name '*.S' |
xargs wc -l` over the old tree:

| | Files | Lines |
|---|---|---|
| `firmware/` | 215 | 72,263 |
| `bootloader/` | 45 | 8,715 |
| `tests/` | 106 | 38,775 |
| `docs/` | 35 | 33,222 |

And inside `firmware/`, by area — this is the table the rest of the section
argues over:

| Area | Lines | |
|---|---|---|
| `ui` | 25,235 | of which 20,544 is generated: `font_atlas.c` 10,636, `launcher_assets.c` 9,908 |
| `codec` | 14,180 | libmad 10,216 · flac 1,054 · mp3 948 · tag 759 · aiff 551 |
| `hfs` | 10,804 | of which the write path is 2,050 |
| `hal` | 5,504 | |
| `player` | 3,702 | |
| `boot` | 2,955 | |
| `usb` | 2,150 | |
| `vfs` | 1,344 | |
| `library` | 1,205 | |
| `lib` | 1,098 | |
| `storage` | 911 | `block` adds 772 |
| `diag` | 710 | |
| `db` | 700 | |
| `update` | 672 | |
| `board` | 321 | |

Two figures change the argument on their own. **The UI is 81% generated** — the
hand-written part is about 4,700 lines, not 25,000. And **libmad is 72% of the
audio tree**; with the other ported decoders and the tag reader, 95% of the audio
code is code somebody else wrote.

### 16.3 Three levels of carrying

Every row below declares one of these, because "we reuse the HFS+ reader" means
three different things and the difference between them is months:

1. **Code** — copied, adapted to DenPod's interfaces, kept under its own licence.
2. **Rewritten from the knowledge** — the old file is read, the new file is written.
3. **Knowledge only** — what the old code taught is in this document, and no line
   of it crosses.

### 16.4 The decoders — code

| | Lines | Level |
|---|---|---|
| `codec/libmad` | 10,216 | code |
| `codec/flac` | 1,054 | code |
| `codec/mp3`, `aiff`, `tag` | 2,258 | code |
| ALAC, AAC-LC, WAV | — | new |

**libmad and FLAC are carried; ALAC, AAC-LC and WAV are written here.** The split
is not preference: the two carried ones are the two that would take months to
reproduce and are already correct in fixed point, and the three new ones are what
§11.3 asks for and the old tree never had.

**Sourcing is not limited to the previous repository.** A decoder may be taken from
anywhere whose licence allows it — upstream, or another project — whenever that
saves real time. The consequence is unchanged and already accepted: whatever enters
this way brings the GPL with it (§12.5), and the NOTICE file of §15.9 names it.

### 16.5 The HFS+ reader — code, and its writer — left

**8,754 lines of reader are carried and 2,050 lines of writer are not carried at
all.** This is the single cleanest decision in the section, and it is clean because
§9.4 removed the device's metadata writer: the writer has no caller in DenPod.

It is also the part of the old tree most worth keeping, and the tests say so: the
`hfsplus` suite is 14,288 lines against 10,804 of implementation. Nothing else in
the old repository was tested at that ratio.

The writer is left for a second reason that belongs in the record: the previous
project's own notes describe it as unfinished with a defect nobody could close. A
file that is both unreachable and known-broken does not need a decision — it needs
a deletion.

### 16.6 The HAL — knowledge first, code second

**5,504 lines, of which the register work is Rockbox's** (§12.5). This is the one
area where copying is cheaper than understanding: the sequences, the ordering of
the clock bring-up, and the block of undocumented codec registers (§11.16) are a
description of a chip, not a design.

So: the register sequences are read, understood where they can be, and adapted into
`den_`-prefixed HAL functions (§15.4). Where a sequence cannot be explained, it is
carried with a comment saying so — which is exactly what the working driver does.

`board/` (321 lines) is carried as code, because §12.3 makes it the only place
allowed to know a board exists. `storage/` and `block/` (1,683 together) are carried
as code: ATA, sector counts, and the LBA48 arithmetic that §9.8 needs.

### 16.7 The bootloader — the verification is code, the flow is rewritten

8,715 lines, and the split does not follow the file boundaries.

**Carried:** the image format and its records (§10.4), the boot state's
representation, and the ed25519 verification measured at 8,976 bytes (§13.10).

**Rewritten:** the flow. §10 puts two masters in one partition and runs
`trying`/`good`/`failed` with a fallback slot — the old bootloader had neither,
because the old design never had a second image slot.

### 16.8 The transport — what this section adds back

**§7.7 describes a sync and never says how a byte reaches the device. §9.4 makes
the music volume write-once. Put together, those two sentences already decide it,
and nobody had said it out loud: the device is a USB mass-storage bridge, and the
Mac does the writing.**

The consequences run through three sections at once:

- **The companion writes the audio files and `denpod-index` through macOS's own
  HFS+ implementation.** DenPod's firmware therefore needs no HFS+ writer at all —
  which is why §16.5 can leave 2,050 lines behind, and why §9.4's write-once is a
  description of reality rather than a promise about discipline.
- **The LUN is the music volume, not the disk.** The old USB disk mode handed the
  whole disk to the host (§1.4), which was right for a backup tool and wrong for a
  sync: a Mac that can see the state partition can corrupt the record that explains
  a failure. The carried code changes its surface.
- **The USB code is carried, not left** (2,150 lines, and the reference image at
  108,296 bytes with 20,728 bytes of headroom). It is the only part of the old tree
  that was already doing the job DenPod needs.

**This is the one place where §16 corrects an earlier section instead of archiving
it**, and §7.7 and §9.4 gain one sentence each in the same commit — the rule §14.14
sets for exactly this case.

### 16.9 The tests — two suites, with the code they test

| Suite | Lines | Level |
|---|---|---|
| `hfsplus` | 14,288 | code, ported with the reader |
| `image` | 3,871 | code, ported with the image format |
| everything else | 20,616 | left |

The carried tests are written against the old interfaces, so they are ported in the
same act as the code they test. A test that has to be rewritten before it can run
is not evidence (§14.2); a test ported with its subject is.

### 16.10 What is left behind, and why that is not failure

Six things stay, and every one of them is a **design change rather than unfinished
work** — the distinction matters, because the previous project's notes described
several of these as pending:

| Left behind | Lines | Because |
|---|---|---|
| The metadata writer, and the inner/outer write diagnostics | 2,050 + `diag` 710 | §9.4 removed the device's metadata writer; there is nothing to write to |
| `vfs` | 1,344 | §12.18 refuses a filesystem abstraction |
| `db` | 700 | §9.9's index is one immutable file |
| `update` | 672 | §7.8's three flows run in the companion |
| `player`, `library` | 4,907 | §12.2's model layer is written new |
| `ui` | 25,235 | 20,544 generated by a tool that no longer exists, and the design is replaced (§5) |

**A smaller machine that does fewer things is not the same project falling short.**
The old tree carried a journaled write engine and an overlay-free native filesystem
writer, and both were serious work; they are absent here because the design moved
the writing to a Mac that already has an HFS+ implementation, not because anyone
gave up.

### 16.11 The documentation — nothing

**35 files, 33,222 lines, and not one line crosses.** What survives of it is what is
in this document, with its provenance marked where it is measured.

That number is the strongest argument §14.13 has, and it is written here so it does
not have to be argued again: a claim and its evidence in different files is how a
project ends up with 33,222 lines of documentation and an unproven device.

### 16.12 The tools — four carried, one rewritten, one dropped

| Tool | Decision |
|---|---|
| `make-firmware-image.py` | carried, renamed for §15.5 |
| `gen-hfs-unicode-table.py` | carried — §11.3 needs the comparison table, and it is generated |
| `firmware-size.py` | carried — the size check of §13.9 is one of its jobs |
| the evidence collector | carried, in the reduced form §16.11's rule allows |
| `make-ui-font-atlas.py` | rewritten for Playfair and IBM Plex Sans (§5.2) |
| `hdb_build.py` | dropped with `db` |

All of them stay Python 3 with the standard library only (§13.13).

### 16.13 The donor

**The pinned Rockbox commit stays as a reference in the documentation, not as a
dependency.** The patches in `bootloader/hardware/` become knowledge (§16.6), and no
build in this repository will ever run a donor `make` — the donor's tests prove the
donor.

### 16.14 What this section hands to the rest

- **§7.7 and §9.4, one sentence each:** the transport is a mass-storage bridge over
  the music volume only (§16.8).
- **§14.9, two suites with a home:** `hfsplus` and `image` are the first two real
  members of the list, and they arrive with their subjects.
- **And no §17 to hand to:** a metadata writer on the device, a filesystem
  abstraction, a device-side update path and a documentation set outside this file
  are all refused in the block above, which is the only place they need to be.
- **§15.9, the NOTICE gains names:** the decoders carried under §16.4 include code
  from outside the previous repository, and each one is named there.

**Status: `SETTLED`**

**What it costs.** A tree that is 95% somebody else's audio code, which means the
project's own audio work is the three formats nobody else had. Ported code against
new interfaces, in the same act as its tests. A HAL where some sequences are
carried with a comment admitting they are not understood. And a licence that was
decided by what came across rather than by choice.

**What it forbids.** No metadata writer on the device. No filesystem abstraction. No
device-side update path. No second documentation set. No donor build in this
repository. And no ported code without its name in the NOTICE.

---

*The document is complete at revision 31: sixteen sections settled, three parts rejected
(§17 and both appendices), and one section open — §3, with its three questions in
§3.9 and nothing else holding it. Nothing described in these pages has been built.*
