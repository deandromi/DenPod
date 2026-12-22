"""run_suites.py — §14.9's "Boot: verification", and §14.8 case 2.

Every assertion lives here; the C engine only moves bytes. That is on purpose: the
evidence for a refusal should be readable in one place, and the bootloader should not
contain code that exists to be tested.

What this file proves, and what it does not:

  * It proves `tested` in §14.5's sense — a suite ran, on a Mac, against a fake disk.
  * It does **not** prove `run`. Nothing here has been on an iPod, and §14.7 keeps
    "a cut between trying and good on a real device" waiting for one.

Run it with `make host` from bootloader/.
"""

import hashlib
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import bootimage as bi  # noqa: E402
import ed25519_ref  # noqa: E402

ENGINE = os.environ.get(
    "DEN_BOOT_ENGINE",
    os.path.join(HERE, "..", "..", "..", "build", "bootloader", "host", "den_engine"))

OK, ARGUMENT, IO, MAGIC, VERSION, BOARD, RANGE, DIGEST, SIGNATURE, KEY, STATE, \
    NO_IMAGE, TIMEOUT, SIZE, BOOT_INFO, RECORD_CRC = range(16)

NAMES = {
    OK: "ok", ARGUMENT: "argument", IO: "io", MAGIC: "magic", VERSION: "version",
    BOARD: "board", RANGE: "range", DIGEST: "digest", SIGNATURE: "signature",
    KEY: "key", STATE: "state", NO_IMAGE: "no-image", TIMEOUT: "timeout",
    SIZE: "size", BOOT_INFO: "boot-info", RECORD_CRC: "record-crc",
}

WINDOW_LO = 0x08000000
WINDOW_HI = 0x0FFFFFFF


class Failure(Exception):
    pass


class Engine:
    """One long-lived engine process, driven line by line."""

    def __init__(self):
        self.process = subprocess.Popen(
            [ENGINE], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True, bufsize=1)
        if self.process.poll() is not None:
            raise Failure("engine would not start: " + self.process.stderr.read())

    def send(self, command):
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()
        answer = self.process.stdout.readline().strip()
        if not answer:
            raise Failure("engine said nothing to %r" % command)
        return answer

    def run(self, commands):
        return [self.send(command) for command in commands]

    def number(self, command):
        """The first integer in the answer."""
        answer = self.send(command)
        for token in answer.split()[1:]:
            try:
                return int(token)
            except ValueError:
                continue
        raise Failure("no number in %r" % answer)

    def close(self):
        try:
            self.send("quit")
        except Exception:
            pass
        self.process.kill()


class Suite:
    def __init__(self):
        self.passed = 0
        self.failed = 0
        self.current = "?"

    def scenario(self, name):
        self.current = name
        print("  %s" % name)

    def check(self, condition, label):
        if condition:
            self.passed += 1
        else:
            self.failed += 1
            print("    FAIL [%s] %s" % (self.current, label))

    def equal(self, got, want, label):
        self.check(got == want, "%s (got %s, wanted %s)" % (label, got, want))


def new_engine(suite, disk, board=bi.DEV_BOARD):
    engine = Engine()
    engine.run(disk.commands)
    engine.send("board %08x" % board)
    engine.send("window %08x %08x" % (WINDOW_LO, WINDOW_HI))
    return engine


def state_of(engine):
    answer = engine.send("state").split()
    fields = {}
    for token in answer[1:]:
        key, _, value = token.partition("=")
        fields[key] = int(value)
    return fields


def good_disk(active=0):
    """One valid installation in slot 0, marked good, and nothing in slot 1."""
    states = [bi.EMPTY, bi.EMPTY]
    states[active] = bi.GOOD
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.state(0, 1, active, states, [0, 0])
    return disk


# ---------------------------------------------------------------------------
# The five refusals of §10.3, each as its own case
# ---------------------------------------------------------------------------

def refusal_corrupt_image(suite):
    suite.scenario("refusal: corrupt image -> digest")
    disk = good_disk()
    payload = bytearray(bi.firmware_image(4096))
    payload[100] ^= 0xFF
    disk.put_image(0, bytes(payload))     # the manifest still describes the original
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), DIGEST, "a flipped image byte is a digest refusal")
    suite.equal(state_of(engine)["reason"], DIGEST, "the reason is recorded, not recited")
    engine.close()


def refusal_wrong_board(suite):
    suite.scenario("refusal: wrong board -> board")
    disk = bi.Disk()
    disk.header(board=bi.OTHER_BOARD)
    disk.install(0, board=bi.OTHER_BOARD)
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk, board=bi.DEV_BOARD)
    suite.equal(engine.number("decide"), BOARD, "records for another board are refused")
    engine.close()

    suite.scenario("refusal: manifest board disagrees with the header")
    disk = bi.Disk()
    disk.header(board=bi.DEV_BOARD)
    disk.install(0, board=bi.OTHER_BOARD)
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), BOARD, "a manifest for another board is refused")
    engine.close()


def refusal_truncated_image(suite):
    suite.scenario("refusal: truncated image -> range")
    # A manifest that claims more bytes than a slot can hold.
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.put(bi.manifest_sector(0),
             bi.manifest(0, bi.image_sector(0), bi.IMAGE_MAX_BYTES + 512,
                         b"\x00" * 32))
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), RANGE, "a length past the slot is refused")
    engine.close()

    suite.scenario("refusal: image runs past the load window -> range")
    disk = bi.Disk()
    disk.header()
    disk.install(0, manifest_kwargs={"load_address": WINDOW_HI - 16})
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), RANGE, "load address plus length must fit")
    engine.close()

    suite.scenario("refusal: manifest points at the other slot -> range")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.put(bi.manifest_sector(0),
             bi.manifest(0, bi.image_sector(1), 4096,
                         __import__("hashlib").sha256(bi.firmware_image(4096)).digest()))
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), RANGE, "a manifest does not vouch for another area")
    engine.close()


def refusal_truncated_on_the_medium(suite):
    suite.scenario("refusal: the medium truncates the image -> io")
    # The manifest is intact and claims its 4096 bytes; the second half of the
    # image sectors do not answer. A verifier that hashes as it reads has half a
    # digest when the read fails, and must refuse rather than jump to it.
    disk = good_disk()
    engine = new_engine(suite, disk)
    engine.send("readfail %d 4 %d" % (bi.image_sector(0) + 4, IO))
    suite.equal(engine.number("decide"), IO, "a read failure inside the image is io")
    suite.equal(state_of(engine)["reason"], IO, "the reason is recorded, not recited")
    engine.send("readok")
    suite.equal(engine.number("decide"), OK,
                "and the same image verifies once the medium answers again")
    engine.close()


def refusal_zero_length_image(suite):
    suite.scenario("refusal: a manifest claiming zero bytes -> range")
    disk = bi.Disk()
    disk.header()
    disk.install(0, size=0)
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), RANGE, "zero bytes is not an image")
    engine.close()


def refusal_format_version(suite):
    suite.scenario("refusal: wrong format version in the header -> version")
    disk = bi.Disk()
    disk.header(version=2)
    disk.install(0)
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), VERSION,
                "a partition this bootloader does not understand")
    engine.close()

    suite.scenario("refusal: wrong format version in the manifest -> version")
    disk = bi.Disk()
    disk.header()
    disk.install(0, manifest_kwargs={"version": 2})
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), VERSION, "a manifest from another format")
    engine.close()


def refusal_manifest_magic(suite):
    suite.scenario("refusal: bad manifest magic -> magic")
    disk = bi.Disk()
    disk.header()
    disk.install(0, manifest_kwargs={"magic": b"NOTMANI"})
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), MAGIC,
                "the manifest is checked before its contents")
    engine.close()


def refusal_flipped_signature(suite):
    suite.scenario("refusal: one flipped signature bit -> signature, not key")
    image = bi.firmware_image(4096)
    digest = hashlib.sha256(image).digest()
    good = bi.manifest(0, bi.image_sector(0), 4096, digest)
    signature = bytearray(good[68:132])
    signature[7] ^= 0x01
    disk = bi.Disk()
    disk.header()
    disk.put_image(0, image)
    disk.put(bi.manifest_sector(0),
             bi.manifest(0, bi.image_sector(0), 4096, digest,
                         signature=bytes(signature)))
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), SIGNATURE,
                "a valid key and key id, a signature that does not verify")
    engine.close()


def refusal_corrupt_ends(suite):
    # The digest is over the whole image, so both ends have to be inside it: a
    # loop that started one byte late or stopped one byte early would pass a
    # middle-of-image test and miss these two.
    for end, at in [("first", 0), ("last", -1)]:
        suite.scenario("refusal: corrupt %s image byte -> digest" % end)
        disk = good_disk()
        payload = bytearray(bi.firmware_image(4096))
        payload[at] ^= 0xFF
        disk.put_image(0, bytes(payload))
        engine = new_engine(suite, disk)
        suite.equal(engine.number("decide"), DIGEST,
                    "the %s byte is inside the digest" % end)
        engine.close()


def refusal_without_spare(suite):
    suite.scenario("§10.5: verification failure and absent promotion can both end at 04/11/F8")
    for damaged in (False, True):
        disk = bi.Disk()
        disk.header()
        disk.install(0)
        if damaged:
            payload = bytearray(bi.firmware_image(4096))
            payload[17] ^= 0xff
            disk.put_image(0, bytes(payload))
        disk.state(0, 10, 0, [bi.GOOD if damaged else bi.TRYING, bi.EMPTY], [0, 0])
        engine = new_engine(suite, disk)
        try:
            for _ in range(3):
                suite.equal(engine.number("decide"), DIGEST if damaged else OK,
                            "verify before handoff, with no subsequent promotion")
                engine.send("reload")
            previous = state_of(engine)
            suite.equal(engine.number("decide"), NO_IMAGE, "no eligible slot remains")
            state = state_of(engine)
            suite.equal((state["active"], state["s0"], state["a0"], state["s1"]),
                        (0, bi.FAILED, 3, bi.EMPTY), "the photographed band 0xF8")
            suite.equal(state["gen"], previous["gen"] + 1,
                        "only the failure transition writes, preserving the previous copy")
        finally:
            engine.close()


def refusal_both_slots_failed(suite):
    suite.scenario("refusal: both slots failed -> no image")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.install(1)
    disk.state(0, 1, 0, [bi.FAILED, bi.FAILED], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), NO_IMAGE, "no slot may be tried")
    suite.equal(state_of(engine)["reason"], NO_IMAGE, "and the reason is on the record")
    generation = state_of(engine)["gen"]
    suite.equal(engine.number("decide"), NO_IMAGE, "still no slot on reset")
    suite.equal(state_of(engine)["gen"], generation, "a repeated refusal preserves the older record")
    engine.close()


def refusal_wrong_key(suite):
    suite.scenario("refusal: wrong key -> signature")
    disk = bi.Disk()
    disk.header()
    disk.install(0, manifest_kwargs={"seed": bi.OTHER_SEED})
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), SIGNATURE, "a correctly made signature by the wrong key")
    engine.close()

    suite.scenario("refusal: a manifest naming another key -> key")
    disk = bi.Disk()
    disk.header()
    disk.install(0, manifest_kwargs={"key_id": 0x1234})
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), KEY, "the key label is refused before the arithmetic")
    engine.close()


def refusal_boot_state(suite):
    suite.scenario("refusal: two state copies at the same generation -> state")
    disk = good_disk()
    disk.state(1, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])   # same generation as copy 0
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), STATE, "an ambiguity is refused, not resolved")
    engine.close()

    suite.scenario("refusal: state names a slot that does not exist -> state")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.state(0, 1, 7, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), STATE, "active_slot 7 is not a slot")
    engine.close()

    suite.scenario("refusal: no state at all -> no image")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), NO_IMAGE, "a device with no boot state has no image")
    engine.close()

    suite.scenario("refusal: a torn state record is not a boot")
    disk = good_disk()
    disk.put(bi.state_sector(0), b"\xAA" * bi.SECTOR)   # both copies unusable
    disk.put(bi.state_sector(1), b"\x55" * bi.SECTOR)
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), NO_IMAGE, "unreadable state means no image, not a guess")
    engine.close()


def refusal_records(suite):
    suite.scenario("refusal: corrupt record -> its own code")
    disk = good_disk()
    block = bytearray(bi.manifest(0, bi.image_sector(0), 4096,
                                 __import__("hashlib").sha256(bi.firmware_image(4096)).digest()))
    block[200] ^= 0xFF          # inside the padding, so only the CRC notices
    disk.put(bi.manifest_sector(0), bytes(block))
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), RECORD_CRC, "a bad manifest CRC is not a bad image")
    engine.close()

    suite.scenario("refusal: bad header magic")
    disk = bi.Disk()
    disk.put(bi.RECORDS_SECTOR + bi.SEC_HEADER, bi.header(magic=b"NOTDENPB"))
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), MAGIC, "the header is checked before its contents")
    engine.close()


# ---------------------------------------------------------------------------
# §10.5: three starts, then the previous slot takes over
# ---------------------------------------------------------------------------

def three_starts_then_fallback(suite):
    suite.scenario("three starts without a promotion, then the previous slot")
    disk = bi.Disk()
    disk.header()
    disk.install(0)                                    # the known-good image
    payload = bytearray(bi.firmware_image(4096))
    disk.install(1)                                    # the new image ...
    payload[64] ^= 0x01
    disk.put_image(1, bytes(payload))                  # ... whose bytes do not match
    disk.state(0, 5, 1, [bi.GOOD, bi.TRYING], [0, 0])

    engine = new_engine(suite, disk)
    for attempt in range(1, 4):
        suite.equal(engine.number("decide"), DIGEST, "start %d of the bad image fails" % attempt)
        fields = state_of(engine)
        suite.equal(fields["a1"], attempt, "the attempt is counted before the jump")
        suite.equal(fields["s0"], bi.GOOD, "the good slot is untouched")
        engine.send("reload")                          # the next boot remembers only the disk

    suite.equal(engine.number("decide"), OK, "the fourth start falls back")
    fields = state_of(engine)
    suite.equal(fields["s1"], bi.FAILED, "three starts marked the slot failed")
    suite.equal(fields["active"], 0, "and the active slot moved to the working image")
    engine.close()


def fallback_survives_a_cut_during_the_count(suite):
    suite.scenario("§14.8 case 2: a cut between trying and good")
    # The two writes a new image causes are the attempt (before the jump) and the
    # promotion (after the self-test). A cut can land on either. Neither may leave a
    # state that cannot be read, and neither may cost the slot that has proven itself.
    for cut in range(0, 3):
        disk = bi.Disk()
        disk.header()
        disk.install(0)                                   # known good
        disk.install(1)                                   # the new image, also valid
        disk.state(0, 9, 1, [bi.GOOD, bi.TRYING], [0, 0])

        engine = new_engine(suite, disk)
        engine.send("cut %d" % cut)
        engine.send("decide")            # write #1: the attempt, before the jump
        engine.send("promote 1")         # write #2: the firmware promoting itself
        engine.send("uncut")
        engine.send("reload")

        fields = state_of(engine)
        suite.check(fields.get("loaded") == 1,
                    "cut %d: the state still reads back" % cut)
        suite.equal(fields.get("s0"), bi.GOOD,
                    "cut %d: the proven slot is still proven" % cut)
        suite.equal(engine.number("decide"), OK, "cut %d: the device still boots" % cut)
        engine.close()

    # And the case the section is really about: a bad new image, whose promotion never
    # happens, with the power cut at every write on the way to the fallback.
    for cut in range(0, 6):
        disk = bi.Disk()
        disk.header()
        disk.install(0)
        payload = bytearray(bi.firmware_image(4096))
        disk.install(1)
        payload[9] ^= 0xFF
        disk.put_image(1, bytes(payload))                 # signed manifest, wrong bytes
        disk.state(0, 9, 1, [bi.GOOD, bi.TRYING], [0, 0])

        engine = new_engine(suite, disk)
        engine.send("cut %d" % cut)
        for _ in range(6):                                # six boots, some of them cut
            engine.send("decide")
        engine.send("uncut")
        engine.send("reload")
        fields = state_of(engine)
        suite.check(fields.get("loaded") == 1,
                    "bad image, cut %d: the state still reads back" % cut)

        # §10.5's promise, literally: three boots of the bad image and then a working
        # device. While the power was being cut, the attempts could not be recorded at
        # all, so those boots did not count — and that is the point of refusing to
        # launch an image whose attempt was not written down.
        boots = 0
        outcome = None
        while boots < 5:
            boots += 1
            outcome = engine.number("decide")
            if outcome == OK:
                break
            engine.send("reload")
        suite.equal(outcome, OK, "bad image, cut %d: the device reaches a working image" % cut)
        suite.check(boots <= 4, "bad image, cut %d: within three tries and a fallback (took %d)"
                    % (cut, boots))
        suite.equal(state_of(engine).get("active"), 0,
                    "bad image, cut %d: and it is the proven one" % cut)
        engine.close()


def promotion_by_the_thing_being_tested(suite):
    suite.scenario("the firmware promotes itself")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.state(0, 3, 0, [bi.TRYING, bi.EMPTY], [0, 0])

    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), OK, "an unproven image is tried")
    fields = state_of(engine)
    suite.equal(fields["s0"], bi.TRYING, "trying until something proves it")
    suite.equal(fields["a0"], 1, "and the attempt is on the record")

    before = engine.number("writes")
    suite.equal(engine.number("promote 0"), OK, "the image promotes itself")
    fields = state_of(engine)
    suite.equal(fields["s0"], bi.GOOD, "now good")
    suite.equal(fields["a0"], 0, "and the attempts are cleared")

    after = engine.number("writes")
    suite.check(after > before, "the promotion reached the disk")
    suite.equal(engine.number("decide"), OK, "a good image boots")
    suite.equal(engine.number("writes"), after, "and needs no write to be launched")
    engine.close()


def promotion_from_the_wrong_slot_is_refused(suite):
    suite.scenario("a promotion for a slot that is not running is refused")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.state(0, 3, 0, [bi.TRYING, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), OK, "boots slot 0")
    suite.equal(engine.number("promote 1"), STATE, "slot 1 is not the one that booted")
    engine.close()


def promotion_survives_a_failed_write(suite):
    suite.scenario("a promotion whose write fails once is retried, not short-circuited")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.state(0, 3, 0, [bi.TRYING, bi.EMPTY], [0, 0])

    engine = new_engine(suite, disk)
    engine.send("state")                 # the state the running firmware holds
    engine.send("iofail 1 %d" % IO)
    suite.equal(engine.number("promote 0"), IO, "the first promotion write fails")
    engine.send("iofail 0 %d" % IO)
    suite.equal(engine.number("promote 0"), OK,
                "the retry writes instead of believing the failed attempt")

    # Read the medium, not the process: a promotion that did not land is not a
    # promotion, and the three-start rule must not fail a working image because
    # memory said good and the disk still said trying.
    fields = state_of(engine)
    suite.equal(fields["s0"], bi.GOOD, "the medium holds the promotion")
    suite.equal(fields["a0"], 0, "and the attempts are cleared")

    engine.send("reload")                # a fresh power-on remembers only the disk
    fields = state_of(engine)
    suite.equal(fields["s0"], bi.GOOD, "still good after a power-on")
    engine.close()


def unrecordable_attempt(suite):
    suite.scenario("an attempt that cannot be recorded is not launched")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.state(0, 3, 0, [bi.TRYING, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    engine.send("ioerr %d" % IO)
    suite.equal(engine.number("decide"), STATE, "refused, because the count would be lost")
    engine.close()

    suite.scenario("a proven image is launched even when the state cannot be written")
    disk = good_disk()
    engine = new_engine(suite, disk)
    engine.send("ioerr %d" % IO)
    suite.equal(engine.number("decide"), OK, "a good image needs no write, so it boots")
    engine.close()


# ---------------------------------------------------------------------------
# §12.15: the handoff
# ---------------------------------------------------------------------------

def handoff_page(suite):
    suite.scenario("the boot-info page the firmware is handed")
    disk = good_disk()
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), OK, "boots")

    block = bytes.fromhex(engine.send("info").split()[1])
    suite.equal(len(block), 128, "the page is a fixed 128 bytes")
    suite.equal(block[0:8], b"DENPINFO", "with a magic the firmware can check")
    suite.equal(int.from_bytes(block[12:16], "little"), bi.DEV_BOARD, "it says whose board")
    suite.equal(int.from_bytes(block[16:20], "little"), 0, "and which slot it came from")
    suite.equal(int.from_bytes(block[20:24], "little"), 0x08000000, "where it was loaded")
    suite.equal(int.from_bytes(block[24:28], "little"), 4096, "how long it is")
    suite.equal(int.from_bytes(block[28:30], "little"), bi.KEY_ID, "which key verified it")
    suite.equal(block[30], 1, "and that it was verified")
    suite.equal(block[32:64], __import__("hashlib").sha256(bi.firmware_image(4096)).digest(),
                "with the digest that was actually checked")
    suite.equal(engine.send("infocheck " + block.hex()).split()[1], "0",
                "the firmware's own check accepts it")

    broken = bytearray(block)
    broken[20] ^= 0x01
    suite.equal(engine.send("infocheck " + bytes(broken).hex()).split()[1], str(BOOT_INFO),
                "a page altered in flight is refused")
    engine.close()


def refusal_unaligned_load_address(suite):
    suite.scenario("refusal: unaligned load address -> range")
    disk = bi.Disk()
    disk.header()
    disk.install(0, manifest_kwargs={"load_address": 0x08000001})
    disk.state(0, 1, 0, [bi.GOOD, bi.EMPTY], [0, 0])
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), RANGE, "unaligned entry point is refused")
    engine.close()


def good_corrupt_slot_falls_back(suite):
    suite.scenario("§10.5: a GOOD slot failing verify is demoted and falls back after three boots")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    payload = bytearray(bi.firmware_image(4096))
    payload[17] ^= 0xFF
    disk.put_image(0, bytes(payload))
    disk.install(1)
    disk.state(0, 10, 0, [bi.GOOD, bi.GOOD], [0, 0])

    engine = new_engine(suite, disk)
    for attempt in range(1, 4):
        suite.equal(engine.number("decide"), DIGEST,
                    "attempt %d fails digest and demotes GOOD slot" % attempt)
        fields = state_of(engine)
        suite.equal(fields["s0"], bi.TRYING, "demoted to trying on attempt %d" % attempt)
        suite.equal(fields["a0"], attempt, "attempts == %d" % attempt)
        engine.send("reload")

    suite.equal(engine.number("decide"), OK, "fourth boot falls back to spare slot")
    fields = state_of(engine)
    suite.equal(fields["active"], 1, "active switched to slot 1")
    suite.equal(fields["s0"], bi.FAILED, "broken slot marked failed")
    engine.close()


def damaged_good_fallback_when_demotion_cannot_commit(suite):
    # The damaged-state exception to §10.5's three boots: an active GOOD slot whose
    # bytes no longer match its manifest, and a state partition whose write (always
    # to the alternate copy, den_records.c) does not land. The demotion cannot
    # commit, so the durable state would name the corrupt slot on every restart --
    # unless the proven spare is verified and launched instead. GOOD needs no write
    # to launch; that asymmetry is what makes the exception possible at all.

    def damaged_disk(spare_state=bi.GOOD, spare_board=bi.DEV_BOARD, spare=True):
        disk = bi.Disk()
        disk.header()
        disk.install(0)
        payload = bytearray(bi.firmware_image(4096))
        payload[17] ^= 0xFF
        disk.put_image(0, bytes(payload))        # bytes no longer match the manifest
        if spare:
            disk.install(1, board=spare_board)
        disk.state(0, 10, 0, [bi.GOOD, spare_state], [0, 0])
        return disk

    def decide_parts(engine):
        parts = engine.send("decide").split()
        return int(parts[1]), int(parts[2])

    def fail_alternate_state_write(engine):
        # Copy 0 holds the only state (generation 10), so den_state_write's target
        # is copy 1: refuse writes to that one sector and let everything else
        # answer. A workaround that overwrote copy 0 would succeed here, and the
        # generation assertions below would catch it.
        engine.send("writefail %d 1 %d" % (bi.state_sector(1), IO))

    suite.scenario("control: the same damaged GOOD, writable state demotes as before")
    engine = new_engine(suite, damaged_disk())
    outcome, _slot = decide_parts(engine)
    suite.equal(outcome, DIGEST, "a writable demotion is a refusal, not an immediate spare boot")
    fields = state_of(engine)
    suite.equal(fields["s0"], bi.TRYING, "and the demotion committed")
    suite.equal(fields["a0"], 1, "with its first attempt counted")
    suite.equal(fields["reason"], DIGEST, "and the reason recorded")
    engine.close()

    suite.scenario("damaged GOOD active, state write fails, GOOD spare boots")
    engine = new_engine(suite, damaged_disk())
    suite.equal(state_of(engine)["gen"], 10, "the state is verified before the write failure is armed")
    fail_alternate_state_write(engine)           # the alternate copy never lands a write
    outcome, slot = decide_parts(engine)
    suite.equal(outcome, OK, "the device boots instead of refusing this image forever")
    suite.equal(slot, 1, "from the proven spare slot")

    block = bytes.fromhex(engine.send("info").split()[1])
    suite.equal(int.from_bytes(block[16:20], "little"), 1, "the boot-info page names the spare slot")
    suite.equal(block[30], 1, "and says it was verified")
    suite.equal(block[32:64], hashlib.sha256(bi.firmware_image(4096)).digest(),
                "with the spare's checked digest")
    suite.equal(int.from_bytes(block[64:68], "little"), 10,
                "and the generation of the state still on the disk (the failed write did not advance it)")
    suite.equal(engine.send("infocheck " + block.hex()).split()[1], "0",
                "the firmware's own check accepts the page")

    fields = state_of(engine)
    suite.equal(fields["loaded"], 1, "a state still reads back")
    suite.equal(fields["gen"], 10, "at the same generation: the sole newest copy was not overwritten")
    suite.equal(fields["s0"], bi.GOOD, "the corrupt slot is not demoted in a state nobody wrote")
    suite.equal(fields["a0"], 0, "and no attempt is invented in memory")
    suite.equal(fields["active"], 0, "and the active slot on the disk is unchanged")
    suite.equal(engine.number("promote 1"), OK,
                "firmware accepts the already-GOOD spare named by the handoff")
    fields = state_of(engine)
    suite.equal(fields["active"], 0,
                "the no-write promotion does not invent a takeover")
    suite.equal(fields["gen"], 10,
                "and it does not advance the state generation")

    engine.send("reload")                        # the next power-on, write still refusing
    outcome, slot = decide_parts(engine)
    suite.equal(outcome, OK, "and the next restart recovers the same way")
    suite.equal(slot, 1, "again from the spare")
    engine.close()

    suite.scenario("damaged GOOD active, one write fails, spare takeover commits")
    engine = new_engine(suite, damaged_disk())
    engine.send("iofail 1 %d" % IO)             # only the demotion write fails
    outcome, slot = decide_parts(engine)
    suite.equal(outcome, OK, "the verified GOOD spare still boots")
    suite.equal(slot, 1, "and the handoff names that spare")
    fields = state_of(engine)
    suite.equal(fields["active"], 1, "the takeover write commits")
    suite.equal(fields["gen"], 11, "with exactly one new state generation")
    suite.equal(engine.number("promote 1"), OK,
                "firmware promotion is already complete and needs no write")
    suite.equal(state_of(engine)["gen"], 11, "without a second generation")
    engine.send("reload")
    outcome, slot = decide_parts(engine)
    suite.equal((outcome, slot), (OK, 1),
                "the next boot starts directly from the committed active slot")
    engine.close()

    suite.scenario("damaged GOOD active, state write fails, TRYING spare is not launched")
    engine = new_engine(suite, damaged_disk(spare_state=bi.TRYING))
    fail_alternate_state_write(engine)
    outcome, _slot = decide_parts(engine)
    suite.equal(outcome, DIGEST, "an unproven spare keeps the original refusal")
    fields = state_of(engine)
    suite.equal(fields["s1"], bi.TRYING, "the spare is still trying")
    suite.equal(fields["a1"], 0, "with no attempt recorded for it: none may be launched unrecorded")
    suite.equal(fields["s0"], bi.GOOD, "and the active slot is unchanged on the disk")
    engine.close()

    suite.scenario("damaged GOOD active, state write fails, bad GOOD spare keeps the original refusal")
    engine = new_engine(suite, damaged_disk(spare_board=bi.OTHER_BOARD))
    fail_alternate_state_write(engine)
    outcome, _slot = decide_parts(engine)
    suite.equal(outcome, DIGEST, "the active slot's refusal, not the spare's board refusal")
    fields = state_of(engine)
    suite.equal(fields["gen"], 10, "and the state on the disk is untouched")
    engine.close()

    suite.scenario("damaged GOOD active, state write fails, no spare keeps the original refusal")
    engine = new_engine(suite, damaged_disk(spare_state=bi.EMPTY, spare=False))
    fail_alternate_state_write(engine)
    outcome, _slot = decide_parts(engine)
    suite.equal(outcome, DIGEST, "with nothing proven to spare, the refusal stands")
    suite.equal(state_of(engine)["s0"], bi.GOOD, "and no phantom demotion is left in memory or on the disk")
    engine.close()

    suite.scenario("transient IO on a GOOD active slot neither demotes nor falls back")
    disk = bi.Disk()
    disk.header()
    disk.install(0)
    disk.install(1)
    disk.state(0, 10, 0, [bi.GOOD, bi.GOOD], [0, 0])
    engine = new_engine(suite, disk)
    engine.send("readfail %d 4 %d" % (bi.image_sector(0) + 4, IO))
    outcome, _slot = decide_parts(engine)
    suite.equal(outcome, IO, "a read failure inside the image is io, as before")
    fields = state_of(engine)
    suite.equal(fields["s0"], bi.GOOD, "the good slot is not demoted for a transient read")
    suite.equal(fields["reason"], IO, "and the reason is recorded")
    engine.send("readok")
    outcome, slot = decide_parts(engine)
    suite.equal(outcome, OK, "and the same image verifies once the medium answers again")
    suite.equal(slot, 0, "from the original slot, not the spare")
    engine.close()


def empty_device(suite):
    suite.scenario("§10.10: an empty device has no image, and that is not a guess")
    disk = bi.Disk()
    engine = new_engine(suite, disk)
    suite.equal(engine.number("decide"), NO_IMAGE, "nothing written, nothing launched")
    engine.close()


def main():
    if not os.path.exists(ENGINE):
        print("engine not built: %s" % ENGINE)
        return 2

    print("boot: verification (§10.3), boot state (§10.5), handoff (§12.15)")
    suite = Suite()
    for scenario in [
        empty_device,
        refusal_corrupt_image,
        refusal_wrong_board,
        refusal_truncated_image,
        refusal_wrong_key,
        refusal_boot_state,
        refusal_records,
        refusal_format_version,
        refusal_manifest_magic,
        refusal_flipped_signature,
        refusal_corrupt_ends,
        refusal_zero_length_image,
        refusal_truncated_on_the_medium,
        refusal_both_slots_failed,
        refusal_without_spare,
        refusal_unaligned_load_address,
        three_starts_then_fallback,
        fallback_survives_a_cut_during_the_count,
        good_corrupt_slot_falls_back,
        damaged_good_fallback_when_demotion_cannot_commit,
        promotion_by_the_thing_being_tested,
        promotion_from_the_wrong_slot_is_refused,
        promotion_survives_a_failed_write,
        unrecordable_attempt,
        handoff_page,
    ]:
        scenario(suite)

    print("boot suites: %d checks passed, %d failed" % (suite.passed, suite.failed))
    return 0 if suite.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
