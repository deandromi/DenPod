# Session start — DenPod

> Purpose: everything an agent needs before touching a file.
> Status: living. Owner: the owner; every agent.
> The design is `DenPod.md`. There is no other document.

**Use this at the start of every session.** If you were handed a summary, it may be
stale — the repository is the memory, not the summary.

---

## 0. The one rule

**`DenPod.md` is the design, the evidence and the record.** Every decision, every
measured number and every refusal lives in it, next to the promise it serves. If a
fact matters and is not in there, it is not a fact yet.

## 1. Read in this order

1. **`AGENTS.md`** — this file.
2. **`DenPod.md` §0** — what the document is, how it is written, and its contents
   table with the status of every section (`SETTLED`, `OPEN`, `REJECTED`).
3. **The section your work belongs to**, in full, plus the section it hands to and
   the one it receives from. §12.2 fixes the layers; work that crosses two layers
   without a stated seam is wrong by construction.
4. **`DenPod.md` §14.7** — the running list of what is waiting for a device. It is
   the real queue, and it is the closest thing this project has to a task list.
5. **The code**, if any exists. There is none yet.

## 2. What this repository deliberately does not have

Do not create these. Their absence is a decision of §14.13, and adding one breaks
the rule that a claim and its evidence live in the same file.

- No `docs/` tree, no design paper copy, no second markdown that states facts.
- No `log/`, no handoff file, no `state.md`, no task tracker, no ticket numbers.
- No scorecard, no per-change checklist, no decision index. Decisions are named,
  not numbered (§0.5).
- No separate device matrix: it is a table in §14.6.
- No playground. Ideas become proposals; proposals are accepted or refused, and the
  eleven names in §15.13 are what that looks like.

## 3. Branch and GitHub etiquette (mandatory)

### 3.0 Preflight, before you touch a file

Four commands, every session. They are cheap and each one has already cost a day:

```sh
git fetch --prune                    # the real branch list, without the merged ones
git status                           # untracked files that are not yours: leave them
git ls-remote --heads origin         # the branch list is the lock (§3.1)
git log --oneline origin/main -10    # what landed since you last looked
```

Then read §8 for what is red today, so you do not spend an hour on a failure that
is already known and open.

- **Never commit on `main`; merge into it.** Work on one short-lived branch, finish
  it as usual, and then integrate it yourself. There is no pull request and no
  second pair of eyes; you are the reviewer. The steps are fixed:
  1. `git fetch origin && git rebase origin/main`
  2. run the checks your lane owns — a red check means you are not finished
  3. `git checkout main && git merge --ff-only <branch>`
  4. `git push origin main`
  5. delete the branch, locally and on the remote
- **`--ff-only` is the whole guarantee.** It refuses to invent a merge commit, so
  `main` stays linear and every commit on it is one that was tested on a branch.
  If it refuses, you rebase. You do not reach for `--no-ff`, and you never force.
- **If the push is rejected, someone merged first.** Fetch, rebase your branch on
  the new `main`, re-run the checks, and try again. That is the normal case, not an
  error, and it is why the checks are run *after* the rebase and not before it.
- **If you break `main`, you fix it or revert it immediately.** The rule that
  replaced review is this: `main` builds at every commit you leave on it.
- **One branch per task**, named `<area>/<slug>` after §12.2's layers:
  `hal/ata-timeouts`, `audio/flac-port`, `companion/sync-arithmetic`,
  `formats/index-cache`. Never stack one task on another agent's branch.
- **One branch per lane at a time.** If a branch for your lane already exists on the
  remote, finish and merge that one before you open a second. Two branches in one
  lane are two agents editing one layer, which is the shared-budget conflict of
  §12.10 with no diff to show it.
- **Push the branch early** with `git push -u origin <branch>`. Work that exists on
  one machine is not handed off.
- **There is one checkout, and you do not make a second one.** No `git worktree`,
  no `cp -r` of the repository, no directory per branch, no `DenPod-wt-<lane>` next
  to `DenPod`. The owner's `~/Projects/iPod-Software` holds one `DenPod`, and a
  second folder there is not a build detail — it looks like another project, it
  survives the session that made it, and it was found months later holding half a
  branch.

  Parallel lanes do not need one. A lane owns disjoint paths (§3.1), so two agents
  in one checkout touch different files. What a worktree appeared to buy was relief
  from a dirty tree — and the cure for a dirty tree is not a second directory, it
  is **commit and push your branch**, which is already required above. If a build
  needs its own output directory, pass `BUILD=` and keep the checkout.

  If you believe you cannot work without one, that is a blocker to report, not a
  directory to create.
- **Never force-push and never rewrite published history.** Rebase your own branch
  as often as you like; `main` is append-only.
- **One agent per area (§12.2).** Two agents in one layer produce a shared budget
  conflict that no diff shows — see §12.10 on arenas.
- **Commit messages state the claim, not the activity.** "audio: the buffer is sized
  in seconds, not bytes" beats "fix stuff".
- **Do not commit build output.** `build/` is ignored; artefacts that matter are
  named in §15.5 and their hashes go into §14.6.
- **Stage the paths you changed; never `git add -A` and never `git commit -a`.** A
  checkout that other agents are working in is not clean, so a sweep stages their
  untracked work as if it were yours. It happened: one `git add -A` put 74 files
  from four lanes into a single commit on `main`, and nothing was lost only because
  they could be pulled back out again. `git status` first, `git add <path>` per
  path, `git diff --cached` after — and if the staged list shows a path you did not
  write, unstage it and say so.
- **A merged branch is deleted at the same time, on both sides.** `git push origin
  --delete <branch>` and `git branch -d <branch>` are part of the merge, not a
  tidy-up for later. The branch list is the lock (§3.1): a branch that outlives its
  merge makes a free lane look taken, and the next agent either waits for nothing
  or opens a second branch in one lane — which is the failure of §3.1.2 in its
  original form.

### 3.1 Parallel lanes

Several agents work at once. They do not share files, and they do not audit each
other. Two rules make that work: **lanes** and **trust**.

| Lane | Branch prefix | Owns |
|---|---|---|
| tools | `tools/` | `tools/`, the root `Makefile`, `.gitignore` |
| boot | `boot/` | `bootloader/` — the small program of §12.2, and nothing else |
| hal | `hal/` | `shared/core/`, `shared/hal/`, `shared/board/`, `shared/services/display/`, `shared/services/input/` |
| storage | `storage/` | `shared/services/storage/`, `shared/services/state/`, `shared/formats/hfsplus/`, `shared/formats/index/` |
| audio | `audio/` | `shared/services/audio/`, `shared/formats/decoders/` |
| model | `model/` | `shared/model/` — layer 5 of §12.2: the library, the queue, what is playing |
| firmware | `firmware/` | `firmware/` — the main program and the handshake from §10 |
| companion | `companion/` | `companion/` |
| ui | `ui/` | `shared/ui/`, `tests/host/ui/`, `mk/ui.mk` |
| **integrator** | `main` | `DenPod.md`, `AGENTS.md`, `README.md`, `LICENSE`, `shared/` root headers |

**A lane owns a path and nothing outside it.** If your work needs a change in
another lane's path or in a shared root file, you do not make it — you say so in
your commit message and in your report to the owner, and the integrator decides.
This is the only rule that has to hold for parallel work to be possible at all.

**Every directory under `shared/` appears in exactly one row above.** A lane may
own directories in more than one of §12.2's layers — the layer rule constrains
what a file may `#include`, not who may write it — but a directory has one owner.
**If a path you need is not in this table, it is not yours.** Report it and wait.
Two lanes filling the same unclaimed gap is how the table grows a duplicate, and
it will happen twice before anyone notices.

**Creating a file inside another lane's path is the same violation as editing one.**
"Nothing has claimed it yet" is not permission; it is the exact state that produces
two implementations of one module (§3.1.2). It happened: a boot branch added
`tools/image/`, `tools/checks/`, `shared/hal/den_mmu.c` and
`shared/services/state/` on that reasoning, and the result was a checker in
`tools/` that judged every lane at once, and a state log that the storage lane had
already written.

**Trust, do not audit.** Assume another lane's code is correct. Never revert,
reformat, "clean up" or fix code you did not write, even if you are certain it is
wrong — you are probably missing the reason. If a build breaks in someone else's
area, report the failure with the file and the command; do not patch it. The
counterpart binds you too: your area is not up for someone else's opinion, so argue
it in your report instead of editing twice.

**Only `origin/main` comes into your branch.** Never merge or rebase onto another
feature branch; a lane that pulls in another lane's half-finished work is how two
agents end up owning one file.

**The branch list is the lock.** `git fetch && git branch -r` before you start. A
remote branch whose prefix matches a path you need means that path is taken; pick
another task or wait. There are no lock files.

**Commit messages start with the lane.** `tools: …`, `hal: …`, `audio: …`, so
`git log --oneline origin/main` is the coordination view and `git log --grep '^hal:'`
is one lane's history.

### 3.1.1 Shared directories, one file per lane

Two directories are shared on purpose and neither has a single owner. The rule is
one file per lane, and nobody edits a file they do not own:

- **`mk/`** — the root Makefile includes `mk/*.mk`, and each lane owns
  `mk/<lane>.mk` and touches nothing else in that directory. The tools lane
  creates the directory and the includes and never edits a fragment it did not
  write. Without this, every lane needs a change to the root Makefile, which is
  one lane's file — and that is the deadlock this rule exists to prevent.

  **If `mk/<lane>.mk` already exists, edit it.** A second fragment for one lane is
  the same mistake as two implementations of one module: `mk/hal.mk` was written
  twice by two branches of one lane, and the merge had to choose between a
  build that delegates and a build that carries its own flags.

  **A fragment contributes to the root aggregate** — `ALL_TARGETS`,
  `CHECK_TARGETS`, `TEST_TARGETS`, as `mk/boot.mk` does. A fragment that only
  defines its own target is a lane whose suites `make test` never runs and whose
  checks `make checks` never runs, which is worse than having no fragment.
- **`tests/host/`** — each lane owns `tests/host/<lane>/`. `tests/host/fake/` is
  the hal lane's, because the fake HAL is a model of the hardware that lane owns
  (§12.17), and the lane that owns the hardware fixes its own model.

**Merge order is integration order, not permission to start.** A branch may be
opened and worked on before the lane it leans on has merged; it merges after. What
you may never do is build on another lane's *unmerged branch*. If your host build
cannot run until `mk/hal.mk` is included by a root Makefile that does not exist
yet, write your fragment, test it by invoking it directly, and let the include
arrive with the tools lane.

### 3.1.2 One module, one implementation

This is the failure the table above exists to prevent, and it happened: two lanes
each needed a CRC-32C and a state log, each built one, and the merge inherited
`shared/services/state/den_crc32c.c` and `shared/services/storage/den_crc32c.c` —
one name, two APIs, two test suites, and an include that resolves to whichever
copy the reader's path happens to find first.

**A module belongs to the directory that owns it.** If your work needs a function
that is not yours, you include the owner's header, or you stop and say the module
does not exist yet. You do not write a second one — not "just a small one for the
bootloader", not "only what this layer needs". A second implementation is not a
shortcut; it is two contracts that will drift apart the first time one of them is
corrected.

### 3.1.3 Finish the thing, then merge it

**A branch is one finished thing, and it merges the moment it is finished** — not
at the end of the session, not after the next feature. A branch that has been open
longer than a day has stopped being small, and the merge is now a review of two
agents' assumptions instead of one change.

Finish, run your lane's checks, run §3's four steps, push, delete the branch. Then
start the next one. If you pause mid-thing, push the branch anyway (`git push -u
origin <branch>`) and say in your next message where it stands; an unmerged branch
on one machine is not handed off, it is lost.

### 3.1.4 What "green" means before you merge

Green is not "my suite passed when I ran it my way". Before step 3 of §3:

1. `make -f mk/<lane>.mk <lane>-test` — your own suite, from a clean `build/`.
2. `make test` from the root — every lane's suites, because your change may have
   broken a lane that includes the header you edited. A root `make test` that is red
   is not the other lane's problem; it is the merge's.
3. The pinned compiler for anything that ends up in an image (§5). A clang pass is
   not a compile.
4. `make checks`. The five layer refusals it once carried are cleared — §8's
   landed note says how — and the gates report zero known findings at a landed
   HEAD. If the count is not zero, you added one.

A merge that leaves `make test` red is a merge you take back.

### 3.2 The design freeze

**§5 (visual design), §6.2–§6.5 (acceleration, letter ladder, what moves),
§4.3–§4.5 (screens, now playing, queue) and the room are closed.** No agent draws,
colours, sets type, chooses a font, dithers, or builds a screen — not even a stub,
not even in a test.

Panel work is diagnostic only: solid fields and test patterns, because the point is
timing and correctness, not appearance. **The owner opened the UI lane on
2026-11-28.** From that date `shared/ui/` may be written — but only as the
implementation of numbers §5 already settled; the freeze on drawing, colour,
type, dithering and screens stands, and a new visual decision is still the
owner's.

## 4. Before you edit: a Session Brief

Five lines, in the chat, not in a file:

```text
Claim:        what will be true afterwards, in one sentence (§14.2)
Section:      which part of DenPod.md owns it
Area:         which of §12.2's layers, and the branch name
Evidence:     the suite or measurement that will show it (§14.9)
Not touching: files or areas you are deliberately leaving alone
```

Then stop and wait, unless the owner's message already said to proceed.

## 5. Rules that bind every agent here

- **The owner closes a section; an agent proposes** (§14.4). Never mark a section
  `SETTLED`, never edit a status. If something you were given was filled in by an
  agent rather than decided, say which part.
- **`tested` and `run` are different words** (§14.5). A host suite proves `tested`.
  Only a device with a recorded image hash proves `run`.
- **Every number carries its source** (§14.2). A measurement with its command, or a
  labelled bound, or the word unknown. Never an estimate dressed as a number.
- **No floating point in an image**; no divide inside a decoder; no layer skipping a
  layer; no heap; no second thread (§11.4, §12.18, §13.6). These are checked by the
  build, not by review (§13.9) — so build them as checks.
- **C99, one header per module, `den_` on every public symbol** (§13, §15.4).
- **The pinned compiler is `arm-elf-eabi-gcc 9.5.0`** (§13.11). A different one
  invalidates every size in the document — and a host build with clang has not
  compiled your code until the pinned one has. `den_wheel_bar.c` built clean on
  clang and was refused by the pinned compiler on its first division, two lanes
  and one merge later. Run the ARM build before you call a branch green.
- **A check reads the paths its lane owns.** A repo-wide grep that fails on another
  lane's file is a check that blocks work its author cannot fix, and the temptation
  is to weaken it. If an invariant really is repo-wide, it belongs in
  `tools/checks/` and its failure is the integrator's; a lane's own `checks` target
  points at a lane's own sources.
- **Whoever writes a repo-wide check runs it against the tree as it stands that
  day.** `tools/checks/den_check.py` carried `shared/board` as layer 1 for a day —
  a layer that may include nothing at all — so it would have refused every board
  file ever written, and it had no room for a module with one contract and two
  bodies (`den_hw.h` and `den_hw_device.c`, `den_hfs_unicode.h` and its tables).
  Both were faults in the check, not in the files, and both were found only when
  the lanes were merged. A check written against the tree you can see is not a
  check; it is a guess about a tree you cannot.
- **If a change invalidates a measurement, correct `DenPod.md` in the same commit**
  and raise the revision line (§14.14).

## 6. End of a session: three edits, and nowhere else

1. **The revision line** at the top of `DenPod.md`, if anything in it changed — and
   it carries the commit that describes the document. That commit is **one behind by
   construction**, because a file cannot contain the hash of the commit that contains
   it; the next change corrects it. Do not treat the lag as a bug.
2. **§14.6** if a device ran something — with the image hash.
3. **§14.7** if an item was measured, or a new one is now waiting.

Nothing else. No summary file, no log entry, no handoff. If the owner needs a
narrative, it goes in their own notes, not in this repository.

## 7. Hard stops

Stop and report; do not try one more write:

- the device is in an unexpected mode, or a write is about to happen without a
  verified backup;
- a dirty or invalid HFS+ journal on the volume in front of you;
- a proposed fix that is format, erase, repartition, delete the journal or zero
  metadata;
- the only evidence is "it boots";
- a change would need a legal decision the owner has not made — the name clearance
  (§15.12) blocks publication, not code;
- you are about to create a worktree or a second copy of this repository anywhere on
  the machine (§3);
- you are about to mark a section `SETTLED`, push to `main`, or force-push.

## 8. Status today

`DenPod.md` revision 56: §0–§16 written and settled, §17 and both appendices
rejected, §3 open with three questions (§3.9). The owner opened the ui lane on
2026-11-28 (AGENTS.md §3.2), so `shared/ui/` is a lane and no longer a plan.

**Code exists.** Every lane is merged, the UI screens (§4.3), L3a-1 Vinyl Corner
Studio logo (§5.3), §5.6 accent colour setting, bootloader splash/disk/loader,
firmware `0x08000000` image with UI+input wiring, and `den_fw_pack.py` have
landed on `main`, and the whole tree runs green. What that means, in the words
§14.5 uses: **tested**, not *run* — no image here has been on a device (§14.7
remains waiting on hardware).

| Lane | Passes (measured 2026-12-08) | Built with |
|---|---|---|
| boot — image | 61,536-byte reproducible image (`61,532` linked bytes, `34,724` spare in `MOVE`; `61,528` payload bytes, `67,496` spare under §1.4's ceiling), and the §13.9 checks each shown refusing a fixture | pinned compiler 9.5.0 |
| boot — modules | 103 boot-chain verification checks + 137 vector cases; 64 cases across 10 host suites (dfu, diag, disk, service, splash, crc32c, mmu, records, state_log, powercut) | clang, host |
| hal | 7,504 cases/checks across 14 suites; three lane checks; 27,764 bytes of text over 18 objects | clang for the suites, pinned compiler for the sizes |
| storage — disk | 120 cases: block arithmetic 9, state log 23, powercut state 3, powercut matrix 4, ATA 46, index 12, MSC 23; 18 device objects clean | clang, host, and pinned compiler 9.5.0 |
| storage — HFS+ | 509 checks across unicode, volume, btree, catalog, file and disk (byte-identical `good.hfs`), plus 473,306 §14.8 crash/fsck checks with 6/6 post-crash `fsck_hfs -n -f` OK | clang, host, and macOS `fsck_hfs` |
| audio | 12 suites, 96 cases; six corpora exact against their own oracles; the chain 410,130 pairs with zero stalls; twelve objects | clang, host, and the pinned compiler |
| model | 54 cases: queue 15, playback 11, library 19, lists 9 | clang, host, and pinned compiler 9.5.0 |
| firmware | 15 binaries, 142 cases (re-measured 2026-12-12 at `19b582e`, including the `storage_mbr` suite's 8 MBR-unit cases (§9.2); 200k-scale guard, 33 ms load check, §15.7 About & brightness PMU); `firmware-measure` at 200,000 tracks (`4 ms`, `12,195` reads / `49.9 MB`); 488,900-byte `firmware.bin` at `0x08000000` (7,899,708 spare) | clang, host, and pinned compiler 9.5.0 |
| companion | 393 tests (284 `DenPodCompanionTests` + 109 `DenPodAppTests`), 0 warnings in release | swift test |
| ui | 13 suites, 109 cases (frame, type, list, root, albums, now_playing, artists, playlists, spoken, remaining, router, ui_stress, games; worst frame 32 µs); 26 modules compiled with the pinned compiler | clang, host; pinned compiler for the objects |
| tools | 143 tests (`tools-test`); `den_gates.py --at HEAD` (`102` device sources, `0` known/new/fixed); `den_stack` (`5,792/16,384` boot, `9,280/65,536` fw); 34-frame gallery baseline; 14-subsystem ARM926EJ-S QEMU (`SCTLR.A=1`); 12-parser ASan+UBSan fuzz suite with dicts (300,000-iteration campaign 60/60 passed); reproducible builds + `tools-release-local` (`den_key_gen.py`, `den_update_manifest.py`) | python, clang ASan+UBSan, QEMU, and pinned compiler 9.5.0 |

**What was red, and how it stopped being red:** `make checks` reported five
refusals, all from the layer rule of §12.2. Layer 2 was split across
`shared/hal/` and `shared/board/` and the two included each other in both
directions; layer 3's state log included layer 3's CRC-32C across two directories.
The checker allows a same-layer include only inside one directory. Either the layer
is the unit and the rule loosens, or `shared/board/` folds into `shared/hal/`.

**Decided on 2026-11-27, under the owner's explicit delegation: the layer is the
unit** — §12.2's table constrains layers, not directories — **and the checker gains
a duplicate-basename refusal**, because it resolves includes by basename and can
therefore not tell two implementations of one module apart, which is how the
duplicate below survived. The four layer-2 refusals clear when the tools lane lands
the checker change; the fifth clears with the merge below. `shared/board/` stays
where it is, and §12.3's seam with it.

**Landed in `c47cf60`: the gates report 0 known, 0 new, 0 fixed at the landed
HEAD — and the same-layer allowance is per root, so the boot chain still stops
at layer 3 and a planted `bootloader → formats` include is refused.**

**Decided on 2026-11-28 under the integrator's cross-lane authorization: the
core error vocabulary is `shared/core/den_err.h`, a `typedef int32_t den_err`
with seven enumerators (§12.15, §13.7).** `den_error.h` and `den_status.h` are
deleted and every caller returns `den_err` (landed in `41933a8`): duplicate
names became one — `INVALID`→`ARGUMENT`, `NOT_READY`→`STATE`, `DEN_BUSY`→
`DEN_ERR_BUSY`, `IO`→`TIMEOUT` — `FULL` was adopted, and `FORMAT`, `CHECKSUM`,
`END` had no caller and went with their header. The firmware's clock seam
existed only for the split and is gone. The boot image keeps its 712 bytes with
new bytes (§14.11 records both hashes). Module vocabularies — `den_refusal`,
`den_state_status`, `DEN_ATA_*`, `DEN_INDEX_ERR_*`, `DEN_HFS_ERR_*`, the model's
— are untouched and collide with nothing.

**The duplicate that proves §3.1.2:** `shared/services/state/` and
`shared/services/storage/` each hold a `den_crc32c` and a `den_state_log`, written
by two lanes that both needed them. Both pass their own suites. They are one module
with two APIs and they must become one; until then, do not add a third caller.

**Decided on 2026-11-27, under the owner's explicit delegation: the storage copy's
behaviour survives** — §9.5 requires compaction and only it has it — **homed in
`shared/services/state/`**, keeping its `den_state_status` vocabulary, its
1024-byte payload and its two-bank `DNB1` format as the §9.5 partition contract.
The merge is the storage lane's; the boot lane's files that call the old API follow
it. The same decision removes the boot lane's unreferenced `boot-reproducible`, a
second implementation of §14.11's check: `tools-repro` is the one.

**Landed in `16d809f` on 2026-11-27: the duplicate no longer exists.**
`shared/services/state/` holds the survivor and `shared/services/storage/` holds
only the block, ATA and disk modules. The one follow-up is the boot lane's
rewiring, and the fifth refusal has become the survivor's own `den_block.h`
include — the exact same-layer cross-directory shape the checker decision
legalizes.

**The repository you are starting from:** `origin` has exactly one branch, `main`.
There is one checkout and no worktrees. If you find a second directory named after
a branch, it predates §3 and belongs to nobody — say so, do not work in it, and do
not delete what is inside it before checking whether it is merged.

`main` carries six merge commits from the first integration, because those five
branches were checked out in worktrees that would have had to be rebased under the
agents using them. From here §3 holds as written: rebase, `--ff-only`, linear. The
history that exists is published and is not rewound (§3).

**What can start today:** the two decisions above landed on 2026-11-27 under the
owner's delegation, and the same delegation added the model and firmware lanes plus
`shared/services/input/` to the hal lane. Every lane may start: audio, companion,
tools, boot, hal, storage, model, firmware. One writer per lane at a time, and the
branch list is still the lock.

**The first full root run is green: `make test` exit 0 and `make checks` exit 0
— gates 0 known, 0 new, 0 fixed, the image reproduced from two builds — at
`21630d2` on 2026-11-28.** Every lane's suite, every build check and both repo
gates pass in one run, from one tree. All of it is `tested`, §14.5's word: no
device has run any of it.

**All six decoders landed by 2026-11-28 (`d87952e`):** FLAC, ALAC, WAV, AIFF,
MP3 and AAC-LC — each byte-exact against its own pinned upstream or its
generator's own PCM, each resumable through the one house seam, each gapless
by its own mechanism, and each free of float, divide and assembly under the
pinned compiler. The MP4 walk is one module, `den_m4a`, shared by ALAC and AAC
(§3.1.2). The audio arena's first real sizes — FLAC ~78 KiB, ALAC ~193 KiB,
MP3 ~43 KiB, AAC ~178 KiB of state plus ~64 KiB of file-scope scratch — are
the working-set numbers §12.8 has been waiting for, and whether the AAC
scratch moves into the caller-owned struct is the owner's call.

**The chain suite closed the audio arc in `62adbb1` on 2026-11-28:** the six
formats through the full chain — decoder, the equaliser off with its multiply
counter at zero, trim and gain at unity, the ring — byte-exact against each
decoder's own output; FLAC into MP3 into AAC through one ring with nothing
inserted at the seams; and the slice measured per feed call, never above each
decoder's declared unit. The host half of the audio promises is proved; the
volume ladder, the buffer's seconds and the 33 ms deadline stay on §14.7's
bench list, where they have always been.
