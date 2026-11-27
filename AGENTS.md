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
- **Create your worktree outside the checkout** when two agents work at once, so
  neither sees the other's dirty files.
- **Never force-push and never rewrite published history.** Rebase your own branch
  as often as you like; `main` is append-only.
- **One agent per area (§12.2).** Two agents in one layer produce a shared budget
  conflict that no diff shows — see §12.10 on arenas.
- **Commit messages state the claim, not the activity.** "audio: the buffer is sized
  in seconds, not bytes" beats "fix stuff".
- **Do not commit build output.** `build/` is ignored; artefacts that matter are
  named in §15.5 and their hashes go into §14.6.

### 3.1 Parallel lanes

Several agents work at once. They do not share files, and they do not audit each
other. Two rules make that work: **lanes** and **trust**.

| Lane | Branch prefix | Owns |
|---|---|---|
| tools | `tools/` | `tools/`, the root Makefile, `.gitignore` |
| boot | `boot/` | `bootloader/` — the small program of §12.2, and nothing else |
| hal | `hal/` | `shared/hal/`, `shared/board/`, `shared/core/` |
| storage | `storage/` | `shared/services/storage/`, `shared/formats/hfsplus/`, `shared/formats/index/` |
| audio | `audio/` | `shared/services/audio/`, `shared/formats/decoders/` |
| companion | `companion/` | `companion/` |
| **integrator** | `main` | `DenPod.md`, `AGENTS.md`, `README.md`, `LICENSE`, `shared/` root headers |

**A lane owns a path and nothing outside it.** If your work needs a change in
another lane's path or in a shared root file, you do not make it — you say so in
your PR and the integrator decides. This is the only rule that has to hold for
parallel work to be possible at all.

**Trust, do not audit.** Assume another lane's code is correct. Never revert,
reformat, "clean up" or fix code you did not write, even if you are certain it is
wrong — you are probably missing the reason. If a build breaks in someone else's
area, report the failure with the file and the command; do not patch it. The
counterpart binds you too: your area is not up for someone else's opinion, so argue
in the PR instead of editing twice.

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
- **`tests/host/`** — each lane owns `tests/host/<lane>/`. `tests/host/fake/` is
  the hal lane's, because the fake HAL is a model of the hardware that lane owns
  (§12.17), and the lane that owns the hardware fixes its own model.

**Merge order is integration order, not permission to start.** A branch may be
opened and worked on before the lane it leans on has merged; it merges after. What
you may never do is build on another lane's *unmerged branch*. If your host build
cannot run until `mk/hal.mk` is included by a root Makefile that does not exist
yet, write your fragment, test it by invoking it directly, and let the include
arrive with the tools lane.

### 3.2 The design freeze

**§5 (visual design), §6.2–§6.5 (acceleration, letter ladder, what moves),
§4.3–§4.5 (screens, now playing, queue) and the room are closed.** No agent draws,
colours, sets type, chooses a font, dithers, or builds a screen — not even a stub,
not even in a test.

Panel work is diagnostic only: solid fields and test patterns, because the point is
timing and correctness, not appearance. The UI lane does not exist yet and is not
created by an agent; the owner opens it.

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
  invalidates every size in the document.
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
- you are about to mark a section `SETTLED`, push to `main`, or force-push.

## 8. Status today

`DenPod.md` revision 31: §0–§16 written and settled, §17 and both appendices
rejected, §3 open with three questions (§3.9). **No code exists.** Nothing in the
document has been built, so the first real work is Phase 0 in §16's order: the HAL,
which everything else waits on.
