#!/usr/bin/env python3
"""test_image_tools.py — the release key and update manifest tools.

Two host tools now write the bytes a release is made of, and neither is allowed to
be self-certifying:

  * `den_key_gen.py` generates the one ed25519 keypair §10.4 compiles in. The
    seed is a secret and is written 0600; the public half is read back through
    `bootloader/check_key.py`, the boot lane's own release gate, rather than
    through a second parser here.
  * `den_update_manifest.py` writes the 512-byte `DENPUPDT` block the companion's
    `UpdateManifest.swift` decodes. Every field is asserted at a literal offset
    from that file's table, and the firmware entry is compared with the signed
    `DENPMANI` record it came from.

What is proven:

   1. a keypair is three files, the seed is 0600 and 32 bytes, and the public
      half in `den_boot_key.c` is the seed's;
   2. `DEN_BOOT_KEY_ID` is sha256(public)[:2] big-endian, with 1 for zero;
   3. `check_key.py --release` accepts the generated key and the key is not the
      development one;
   4. a second generation needs `--force`;
   5. `DENPUPDT` is exactly 512 bytes with every field at the Swift parser's
      offset, the reserved tail zero, and a CRC-32C over the block with its own
      field zeroed;
   6. the firmware entry is the part's signed manifest, the bootloader entry is
      the .ipod's Apple header, and both part origins produce one block;
   7. each malformed input is refused by name, and a refusal writes no output.

Run: make -f mk/tools.mk tools-test
"""

import contextlib
import hashlib
import io
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
IMAGE = os.path.join(ROOT, "tools", "image")
sys.path.insert(0, IMAGE)

import den_fw_pack         # noqa: E402
import den_key_gen         # noqa: E402
import den_update_manifest  # noqa: E402

# Literals, not the module's constants: a test that asks the tool for its own
# offsets proves only that the tool agrees with itself.
SECTOR = 512
RECORDS_AT = 0x4000 * SECTOR
MANIFEST0_AT = RECORDS_AT + SECTOR
BOOTLOADER_CHECKSUM = 0xA1B2C3D4
FIRMWARE_SEED = hashlib.sha256(b"test_image_tools signing key").digest()


def fake_elf(entry=0x08000000):
    """The 52 bytes den_fw_pack.read_elf checks, and nothing else."""
    data = bytearray(52)
    data[0:4] = b"\x7fELF"
    data[4] = 1                     # ELFCLASS32
    data[5] = 1                     # ELFDATA2LSB
    struct.pack_into("<H", data, 18, 40)       # EM_ARM
    struct.pack_into("<I", data, 24, entry)    # e_entry
    return bytes(data)


def write(path, data):
    with open(path, "wb") as handle:
        handle.write(data)
    return path


class KeyGeneration(unittest.TestCase):
    """The keypair tool, read back through the boot lane's own gate."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)

    def path(self, name):
        return os.path.join(self.directory, name)

    def generate(self, *extra):
        with contextlib.redirect_stdout(io.StringIO()):
            return den_key_gen.main(["--out-dir", self.directory] + list(extra))

    def seed(self):
        with open(self.path("release.seed.hex"), "r", encoding="ascii") as handle:
            return bytes.fromhex(handle.read().strip())

    def test_three_files_and_a_private_seed(self):
        self.assertEqual(0, self.generate())
        for name in ("release.seed.hex", "den_boot_key.h", "den_boot_key.c"):
            self.assertTrue(os.path.exists(self.path(name)), name)
        mode = stat.S_IMODE(os.stat(self.path("release.seed.hex")).st_mode)
        self.assertEqual(0o600, mode)
        self.assertEqual(32, len(self.seed()))

    def test_the_public_half_is_the_seed_s(self):
        self.generate()
        with open(self.path("den_boot_key.c"), "r", encoding="utf-8") as handle:
            source = handle.read()
        self.assertEqual(den_fw_pack.public_key(self.seed()),
                         den_key_gen.check_key.public_key(source))

    def test_the_key_id_is_the_digest_s_first_two_bytes(self):
        self.generate()
        public = den_fw_pack.public_key(self.seed())
        expected = int.from_bytes(hashlib.sha256(public).digest()[:2], "big") or 1
        with open(self.path("den_boot_key.h"), "r", encoding="utf-8") as handle:
            header = handle.read()
        self.assertIn("#define DEN_BOOT_KEY_ID 0x%04Xu" % expected, header)
        self.assertEqual(expected, den_key_gen.check_key.key_id(header))

    def test_the_zero_digest_falls_back_to_one(self):
        self.assertEqual(1, den_key_gen.key_id_from_digest(b"\x00\x00" + b"\xaa" * 30))
        self.assertEqual(0xAABB,
                         den_key_gen.key_id_from_digest(b"\xaa\xbb" + b"\x00" * 30))

    def test_the_release_gate_accepts_the_generated_key(self):
        self.generate()
        allowed, message = den_key_gen.check_key.gate(self.directory, release=True)
        self.assertTrue(allowed, message)
        self.assertFalse(
            den_key_gen.check_key.is_development_key(
                den_fw_pack.public_key(self.seed())))

    def test_a_second_write_needs_force(self):
        self.generate()
        with self.assertRaises(SystemExit) as caught:
            self.generate()
        self.assertIn("--force", str(caught.exception))
        self.assertEqual(0, self.generate("--force"))

    def test_selftest(self):
        result = subprocess.run(
            [sys.executable, den_key_gen.__file__, "--selftest"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.assertEqual(0, result.returncode, result.stdout)


class UpdateManifestBlock(unittest.TestCase):
    """One signed part, decoded into the companion's envelope."""

    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.mkdtemp()
        cls.elf = write(cls.path("probe.elf"), fake_elf())
        cls.objcopy = cls.path("objcopy")
        with open(cls.objcopy, "w") as handle:
            handle.write('#!/bin/sh\ncp "$3" "$4"\n')
        os.chmod(cls.objcopy, 0o755)

        cls.ipod = write(
            cls.path("bootloader-ipod6g.ipod"),
            struct.pack(">I", BOOTLOADER_CHECKSUM) + b"ip6g" +
            bytes(range(256)) * 2 + b"bootloader")
        with open(cls.ipod, "rb") as handle:
            cls.ipod_bytes = handle.read()

        cls.part = cls.make_part("partition")
        cls.records_part = cls.make_part("records")
        with open(cls.part, "rb") as handle:
            cls.part_bytes = handle.read()
        cls.manifest = cls.part_bytes[MANIFEST0_AT:MANIFEST0_AT + SECTOR]

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.directory)

    @classmethod
    def path(cls, name):
        return os.path.join(cls.directory, name)

    @classmethod
    def make_part(cls, origin):
        path = cls.path("firmware-%s.part" % origin)
        code = den_fw_pack.main(
            ["--elf", cls.elf, "--objcopy", cls.objcopy, "--out-part", path,
             "--privkey-hex", FIRMWARE_SEED.hex(), "--part-origin", origin,
             "--quiet"])
        assert code == 0, "den_fw_pack returned %d" % code
        return path

    def command(self, destination, part=None, bootloader=None, extra=()):
        return ["--part", part or self.part,
                "--bootloader", bootloader or self.ipod,
                "--boot-version", "1.2.3", "--fw-version", "4.5.6",
                "--out", self.path(destination), "--quiet"] + list(extra)

    def generate(self, destination="update.bin", part=None, extra=()):
        output = self.path(destination)
        code = den_update_manifest.main(
            self.command(destination, part=part, extra=extra))
        self.assertEqual(0, code)
        with open(output, "rb") as handle:
            return handle.read()

    def refused(self, needle, destination="refused.bin", part=None,
                bootloader=None, extra=()):
        output = self.path(destination)
        with self.assertRaises(SystemExit) as caught:
            den_update_manifest.main(
                self.command(destination, part=part, bootloader=bootloader,
                             extra=extra))
        self.assertIn(needle, str(caught.exception))
        self.assertFalse(os.path.exists(output), "a refusal wrote an output file")

    def test_every_field_is_at_the_swift_parser_s_offset(self):
        block = self.generate()
        self.assertEqual(512, len(block))
        self.assertEqual(b"DENPUPDT", block[0:8])
        self.assertEqual(1, den_update_manifest._u(block, 8, 2))
        self.assertEqual(0, den_update_manifest._u(block, 10, 2))
        self.assertEqual([1, 2, 3],
                         [den_update_manifest._u(block, 12 + 2 * i, 2)
                          for i in range(3)])
        self.assertEqual([4, 5, 6],
                         [den_update_manifest._u(block, 18 + 2 * i, 2)
                          for i in range(3)])
        self.assertEqual(den_update_manifest._u(self.manifest, 12, 4),
                         den_update_manifest._u(block, 24, 4))
        self.assertEqual(len(self.ipod_bytes), den_update_manifest._u(block, 28, 4))
        self.assertEqual(BOOTLOADER_CHECKSUM,
                         den_update_manifest._u(block, 32, 4))
        self.assertEqual(hashlib.sha256(self.ipod_bytes).digest(), block[36:68])
        self.assertEqual(den_update_manifest._u(self.manifest, 16, 4),
                         den_update_manifest._u(block, 68, 4))
        self.assertEqual(den_update_manifest._u(self.manifest, 20, 4),
                         den_update_manifest._u(block, 72, 4))
        self.assertEqual(den_update_manifest._u(self.manifest, 32, 2),
                         den_update_manifest._u(block, 76, 2))
        self.assertEqual(den_update_manifest._u(self.manifest, 10, 2),
                         den_update_manifest._u(block, 78, 2))
        self.assertEqual(self.manifest[36:68], block[80:112])
        self.assertEqual(self.manifest[68:132], block[112:176])
        self.assertEqual(b"\x00" * 332, block[176:508])

    def test_the_crc_is_the_block_with_its_own_field_zeroed(self):
        self.assertEqual(0xE3069283, den_fw_pack.crc32c(b"123456789"))
        block = self.generate()
        zeroed = block[:508] + b"\x00" * 4
        self.assertEqual(den_update_manifest._u(block, 508, 4),
                         den_fw_pack.crc32c(zeroed))
        tampered = bytearray(block)
        tampered[40] ^= 0xFF
        self.assertNotEqual(den_update_manifest._u(tampered, 508, 4),
                            den_fw_pack.crc32c(bytes(tampered[:508]) + b"\x00" * 4))

    def test_the_firmware_entry_is_the_signed_part_manifest(self):
        block = self.generate()
        self.assertEqual(den_update_manifest._u(self.manifest, 16, 4),
                         den_update_manifest._u(block, 68, 4))
        self.assertEqual(den_update_manifest._u(self.manifest, 20, 4),
                         den_update_manifest._u(block, 72, 4))
        self.assertEqual(self.manifest[36:68], block[80:112])
        self.assertEqual(self.manifest[68:132], block[112:176])
        # The signature is a real one under the key that signed the part.
        self.assertTrue(den_fw_pack.verify(
            den_fw_pack.public_key(FIRMWARE_SEED), block[112:176],
            den_fw_pack.manifest_signing_bytes(self.manifest)))

    def test_the_bootloader_entry_is_the_ipod_header(self):
        block = self.generate()
        self.assertEqual(len(self.ipod_bytes), den_update_manifest._u(block, 28, 4))
        self.assertEqual(int.from_bytes(self.ipod_bytes[0:4], "big"),
                         den_update_manifest._u(block, 32, 4))
        self.assertEqual(hashlib.sha256(self.ipod_bytes).digest(), block[36:68])

    def test_both_part_origins_produce_the_same_block(self):
        self.assertEqual(self.generate(destination="partition.bin"),
                         self.generate(destination="records.bin",
                                       part=self.records_part))

    def test_refuses_a_part_payload_that_is_not_the_manifest_s(self):
        data = bytearray(self.part_bytes)
        data[RECORDS_AT + 256 * SECTOR] ^= 0xFF
        tampered = write(self.path("tampered.part"), bytes(data))
        self.refused("the part's image has sha256", part=tampered)

    def test_refuses_a_firmware_that_disagrees(self):
        wrong = write(self.path("wrong.bin"),
                      b"\x01" * den_update_manifest._u(self.manifest, 20, 4))
        self.refused("is not the manifest's", extra=["--firmware", wrong])

    def test_refuses_a_file_that_is_not_a_boot_partition(self):
        garbage = write(self.path("garbage.bin"), b"\x00" * 4096)
        self.refused("DENPBOOT", part=garbage)

    def test_refuses_a_version_that_is_not_three_numbers(self):
        self.refused("MAJOR.MINOR.PATCH", extra=["--boot-version", "1.2"])

    def test_refuses_a_bootloader_without_the_apple_header(self):
        not_ipod = write(self.path("not-an-ipod.bin"), b"\x00" * 64)
        self.refused("not an iPod 6G bootloader image", bootloader=not_ipod)

    def test_refuses_a_slot_that_disagrees(self):
        self.refused("--slot 1", extra=["--slot", "1"])

    def test_refuses_an_unsigned_signature(self):
        data = bytearray(self.part_bytes)
        data[MANIFEST0_AT + 68:MANIFEST0_AT + 132] = b"\x00" * 64
        crc = den_fw_pack.crc32c(
            bytes(data[MANIFEST0_AT:MANIFEST0_AT + 508]) + b"\x00" * 4)
        data[MANIFEST0_AT + 508:MANIFEST0_AT + 512] = crc.to_bytes(4, "little")
        unsigned = write(self.path("unsigned.part"), bytes(data))
        self.refused("signature is all zero", part=unsigned)

    def test_selftest(self):
        result = subprocess.run(
            [sys.executable, den_update_manifest.__file__, "--selftest"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.assertEqual(0, result.returncode, result.stdout)


class UpdatePackage(unittest.TestCase):
    """`den_fw_pack.py --out-update`: the dual-slot signed package."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)
        self.payload = b"denpod-update-payload" * 40 + bytes(range(256))
        self.payload_path = write(self.path("firmware.bin"), self.payload)

    def path(self, name):
        return os.path.join(self.directory, name)

    def pack(self, name="update.denpod", extra=("--dev",)):
        output = self.path(name)
        code = den_fw_pack.main(
            ["--bin", self.payload_path, "--out-update", output, "--quiet"]
            + list(extra))
        self.assertEqual(0, code)
        with open(output, "rb") as handle:
            return handle.read(), output

    @staticmethod
    def u(block, at, width):
        return int.from_bytes(block[at:at + width], "little")

    def crc_ok(self, block):
        return self.u(block, 508, 4) == den_fw_pack.crc32c(
            block[:508] + b"\x00" * 4)

    def test_valid_package_decodes_field_by_field(self):
        package, _ = self.pack()
        # The helper and the CLI build byte-identical packages.
        self.assertEqual(
            den_fw_pack.update_package_for(
                self.payload, 1, 0x08000000, den_fw_pack.DEV_SEED),
            package)
        self.assertEqual(1536 + len(self.payload), len(package))

        header = package[0:512]
        self.assertEqual(b"DENPUPD1", header[0:8])
        self.assertEqual(1, self.u(header, 8, 2))          # format version
        self.assertEqual(0, self.u(header, 10, 2))         # flags
        self.assertEqual(1, self.u(header, 12, 4))         # board id
        self.assertEqual(0x08000000, self.u(header, 16, 4))
        self.assertEqual(len(self.payload), self.u(header, 20, 4))
        self.assertEqual(0x64B1, self.u(header, 24, 2))    # key id
        self.assertEqual(0, self.u(header, 26, 2))         # reserved
        self.assertEqual(hashlib.sha256(self.payload).digest(), header[28:60])
        self.assertEqual(b"\x00" * 448, header[60:508])
        self.assertTrue(self.crc_ok(header), "update header crc32c")

        for slot, sector, image_sector in ((0, 1, 0x4100), (1, 2, 0x8100)):
            manifest = package[sector * 512:(sector + 1) * 512]
            self.assertEqual(b"DENPMANI", manifest[0:8])
            self.assertEqual(1, self.u(manifest, 8, 2))
            self.assertEqual(slot, self.u(manifest, 10, 2))
            self.assertEqual(1, self.u(manifest, 12, 4))
            self.assertEqual(0x08000000, self.u(manifest, 16, 4))
            self.assertEqual(len(self.payload), self.u(manifest, 20, 4))
            self.assertEqual(image_sector, self.u(manifest, 24, 8))
            self.assertEqual(0x64B1, self.u(manifest, 32, 2))
            self.assertEqual(hashlib.sha256(self.payload).digest(),
                             manifest[36:68])
            self.assertTrue(self.crc_ok(manifest),
                            "slot %d manifest crc32c" % slot)
            self.assertTrue(
                den_fw_pack.verify(
                    den_fw_pack.DEV_PUBLIC_KEY, manifest[68:132],
                    den_fw_pack.manifest_signing_bytes(manifest)),
                "slot %d manifest signature" % slot)

        # No tail padding: the payload is the file's last bytes, exactly.
        self.assertEqual(self.payload, package[1536:])

    def test_custom_key_and_key_id_sign_both_slots(self):
        package, _ = self.pack(
            "custom.denpod",
            ("--privkey-hex", FIRMWARE_SEED.hex(), "--key-id", "0x1234"))
        public = den_fw_pack.public_key(FIRMWARE_SEED)
        self.assertEqual(0x1234, self.u(package[0:512], 24, 2))
        for sector in (1, 2):
            manifest = package[sector * 512:(sector + 1) * 512]
            self.assertEqual(0x1234, self.u(manifest, 32, 2))
            self.assertTrue(den_fw_pack.verify(
                public, manifest[68:132],
                den_fw_pack.manifest_signing_bytes(manifest)))
            self.assertFalse(den_fw_pack.verify(
                den_fw_pack.DEV_PUBLIC_KEY, manifest[68:132],
                den_fw_pack.manifest_signing_bytes(manifest)))

    def test_tampering_breaks_crc_signature_or_digest(self):
        package, _ = self.pack()

        header = bytearray(package)
        header[12] ^= 0x01                                # board id in sector 0
        self.assertFalse(self.crc_ok(bytes(header[0:512])))

        payload = bytearray(package)
        payload[1536] ^= 0x01
        self.assertNotEqual(package[28:60],
                            hashlib.sha256(bytes(payload[1536:])).digest())

        for sector in (1, 2):
            manifest = bytearray(package)
            manifest[sector * 512 + 68] ^= 0x01           # signature byte
            block = bytes(manifest[sector * 512:(sector + 1) * 512])
            self.assertFalse(den_fw_pack.verify(
                den_fw_pack.DEV_PUBLIC_KEY, block[68:132],
                den_fw_pack.manifest_signing_bytes(block)))
            manifest = bytearray(package)
            manifest[sector * 512 + 12] ^= 0x01           # board id field
            block = bytes(manifest[sector * 512:(sector + 1) * 512])
            self.assertFalse(self.crc_ok(block))
            self.assertFalse(den_fw_pack.verify(
                den_fw_pack.DEV_PUBLIC_KEY, block[68:132],
                den_fw_pack.manifest_signing_bytes(block)))

    def test_refusal_without_a_key_writes_nothing(self):
        output = self.path("nokey.denpod")
        with self.assertRaises(SystemExit) as caught:
            den_fw_pack.main(["--bin", self.payload_path,
                              "--out-update", output, "--quiet"])
        self.assertIn("needs a key", str(caught.exception))
        self.assertFalse(os.path.exists(output))

    def test_refusal_of_an_out_of_range_key_id(self):
        output = self.path("bad-key.denpod")
        with self.assertRaises(SystemExit) as caught:
            den_fw_pack.main(["--bin", self.payload_path,
                              "--out-update", output, "--dev",
                              "--key-id", "0x10000", "--quiet"])
        self.assertIn("--key-id must fit in 16 bits", str(caught.exception))
        self.assertFalse(os.path.exists(output))

    def test_summary_names_the_package_and_its_digest(self):
        output = self.path("summary.denpod")
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(0, den_fw_pack.main(
                ["--bin", self.payload_path, "--out-update", output, "--dev"]))
        text = out.getvalue()
        with open(output, "rb") as handle:
            digest = hashlib.sha256(handle.read()).hexdigest()
        self.assertIn("update package", text)
        self.assertIn("update sha256", text)
        self.assertIn(digest, text)


class ReleaseTarget(unittest.TestCase):
    """The local bundle target exists and names every artifact it writes."""

    def test_the_target_names_every_artifact(self):
        with open(os.path.join(ROOT, "mk", "tools.mk"), "r",
                  encoding="utf-8") as handle:
            text = handle.read()
        self.assertIn("tools-release-local:", text)
        for artifact in ("bootloader-ipod6g.ipod", "firmware.bin",
                         "firmware-ipod6g-dev.part",
                         "denpod-firmware-update.denpod",
                         "denpod-update-manifest", "SHA256SUMS.txt"):
            self.assertIn(artifact, text)
        self.assertIn("--out-update", text)
        self.assertIn("shared/services/state/den_boot_key.h", text)
        self.assertIn("shasum -a 256", text)

    def test_the_committed_release_public_key_passes_the_release_gate(self):
        release_dir = os.path.join(ROOT, "keys", "release")
        for name in ("den_boot_key.h", "den_boot_key.c"):
            self.assertTrue(os.path.isfile(os.path.join(release_dir, name)), name)
        for name in os.listdir(release_dir):
            self.assertFalse(name.endswith(".seed.hex"), name)
        self.assertFalse(
            os.path.exists(os.path.join(release_dir, "release.seed.hex")))
        allowed, message = den_key_gen.check_key.gate(
            os.path.join(ROOT, "keys", "release"), release=True)
        self.assertTrue(allowed, message)

    def test_tools_mk_wires_the_release_key_dir(self):
        with open(os.path.join(ROOT, "mk", "tools.mk"), "r",
                  encoding="utf-8") as handle:
            text = handle.read()
        self.assertIn("DEN_RELEASE_KEY_DIR", text)
        self.assertIn("DEN_KEY_DIR", text)
        self.assertIn("DEN_RELEASE=1", text)


class SeedSources(unittest.TestCase):
    """The signing seed reaches den_fw_pack by file or environment, not only argv.

    A seed on the command line is visible in `ps` to every local user for the
    life of the process; the file and env forms exist so a release never has
    to put it there. Exactly one source may name a key (§10.4).
    """

    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.mkdtemp()
        cls.elf = write(cls.path("probe.elf"), fake_elf())
        cls.objcopy = cls.path("objcopy")
        with open(cls.objcopy, "w") as handle:
            handle.write('#!/bin/sh\ncp "$3" "$4"\n')
        os.chmod(cls.objcopy, 0o755)
        cls.seed_file = write(cls.path("release.seed.hex"),
                              FIRMWARE_SEED.hex().encode("ascii") + b"\n")

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.directory)

    @classmethod
    def path(cls, name):
        return os.path.join(cls.directory, name)

    def setUp(self):
        # The env form counts as a source whenever the variable is present,
        # so every test starts from a clean environment.
        self.saved = os.environ.pop(den_fw_pack.SEED_ENV, None)
        self.addCleanup(self.restore_env)

    def restore_env(self):
        os.environ.pop(den_fw_pack.SEED_ENV, None)
        if self.saved is not None:
            os.environ[den_fw_pack.SEED_ENV] = self.saved

    def sign(self, destination, *extra):
        code = den_fw_pack.main(
            ["--elf", self.elf, "--objcopy", self.objcopy,
             "--out-part", self.path(destination), "--quiet"] + list(extra))
        self.assertEqual(0, code)
        with open(self.path(destination), "rb") as handle:
            return handle.read()

    def test_the_file_and_the_hex_sign_identically(self):
        hexed = self.sign("hex.part", "--privkey-hex", FIRMWARE_SEED.hex())
        filed = self.sign("file.part", "--privkey-file", self.seed_file)
        self.assertEqual(hexed, filed)

    def test_the_environment_signs_identically(self):
        hexed = self.sign("hex2.part", "--privkey-hex", FIRMWARE_SEED.hex())
        os.environ[den_fw_pack.SEED_ENV] = FIRMWARE_SEED.hex()
        envved = self.sign("env.part")
        self.assertEqual(hexed, envved)

    def test_two_sources_are_refused(self):
        os.environ[den_fw_pack.SEED_ENV] = FIRMWARE_SEED.hex()
        for extra in (("--dev",), ("--privkey-hex", FIRMWARE_SEED.hex()),
                      ("--privkey-file", self.seed_file)):
            with self.assertRaises(SystemExit) as caught:
                self.sign("conflict.part", *extra)
            self.assertIn("name two keys", str(caught.exception))

    def test_a_bad_seed_file_is_refused_by_name(self):
        bad = write(self.path("bad.seed.hex"), b"not hex\n")
        with self.assertRaises(SystemExit) as caught:
            self.sign("bad.part", "--privkey-file", bad)
        self.assertIn("--privkey-file", str(caught.exception))

    def test_a_missing_seed_file_is_refused_by_name(self):
        with self.assertRaises(SystemExit) as caught:
            self.sign("missing.part", "--privkey-file",
                      self.path("no-such.seed.hex"))
        self.assertIn("cannot read", str(caught.exception))

    def test_a_wrong_length_env_seed_is_refused_by_name(self):
        os.environ[den_fw_pack.SEED_ENV] = "ab" * 31
        with self.assertRaises(SystemExit) as caught:
            self.sign("short.part")
        self.assertIn(den_fw_pack.SEED_ENV, str(caught.exception))


if __name__ == "__main__":
    unittest.main(verbosity=2)
