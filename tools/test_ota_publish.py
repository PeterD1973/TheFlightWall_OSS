"""
Tests for tools/ota_publish.py.  Run with:   python3 -m unittest tools/test_ota_publish.py -v
(from the repository root).  Needs only Python 3 and the `openssl` command.

Every test builds a tiny fake repository in a temp directory and uses a throwaway
signing key, so nothing here touches real firmware, data or keys.
"""
import contextlib
import hashlib
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ota_publish as op  # noqa: E402

CONFIG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ota_assets.json")
MAGICS = {"aircraft": b"FWAC", "airlines": b"FWAL", "airports": b"FWAP", "iata": b"FWIA"}


def quiet(fn, *a, **kw):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = fn(*a, **kw)
    return rc, out.getvalue(), err.getvalue()


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.root = os.path.join(self.tmp, "repo")
        self.out = os.path.join(self.tmp, "releases")
        self.key = os.path.join(self.tmp, "home", "key.pem")
        rc, _, err = quiet(op.main, ["--key", self.key, "keygen"])
        self.assertEqual(rc, 0, err)
        self.pub = os.path.join(self.tmp, "pub.pem")
        with open(self.pub, "w") as f:
            f.write(op.public_pem(self.key))
        self.build_number = 100
        self.write_firmware(b"\xe9" + b"fw-v1" * 100, self.build_number)
        for stem, magic in MAGICS.items():
            self.write_data(stem + ".bin", magic + bytes([2]) + stem.encode() * 20)
        self.write_logo("AAL", b"\x01" * 2048)
        self.write_logo("BAW", b"\x02" * 2048)
        self.write_logo("RYR", b"\x03" * 2048)
        self.write_data("owners.bin", b"FWOW" + bytes([1]) + b"owners")  # optional asset

    # -- fixtures
    def path(self, *p):
        return os.path.join(self.root, *p)

    def write(self, rel, data):
        p = self.path(rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)

    def write_data(self, name, data):
        self.write(f"firmware/data/{name}", data)

    def write_logo(self, icao, data):
        self.write(f"firmware/data/logos/{icao}.bin", data)

    def write_firmware(self, image, build, dirty=False, stamp_ok=True):
        self.write("firmware/.pio/build/esp32dev/firmware.bin", image)
        info = {
            "bin_sha256": hashlib.sha256(image).hexdigest() if stamp_ok else "0" * 64,
            "bin_size": len(image), "build": build, "version": f"abc{build}",
            "dirty": dirty, "target": "esp32dev",
        }
        self.write("firmware/.pio/build/esp32dev/fw_version.json", json.dumps(info).encode())

    # -- actions
    def args(self, *extra):
        return ["--key", self.key, "release", "--root", self.root, "--config", CONFIG,
                "--out", self.out, *extra]

    def release(self, *extra):
        return quiet(op.main, self.args(*extra))

    def manifest(self, seq):
        with open(os.path.join(self.out, f"{seq:04d}", "manifest.json")) as f:
            return json.load(f)

    def verify(self, target, pub=None):
        return quiet(op.main, ["--key", self.key, "verify", target, "--pubkey", pub or self.pub])


class ReleaseBuilding(Base):
    def test_first_release_is_built_signed_and_verifies(self):
        rc, out, err = self.release()
        self.assertEqual(rc, 0, err)
        m = self.manifest(1)
        self.assertEqual(m["seq"], 1)
        self.assertEqual(m["firmware"]["esp32dev"]["build"], 100)
        self.assertEqual(sorted(m["assets"]),
                         ["aircraft.bin", "airlines.bin", "airports.bin", "iata.bin", "owners.bin"])
        self.assertTrue(all(a["ver"] == 1 for a in m["assets"].values()))
        self.assertEqual(m["assets"]["airports.bin"]["fmt"], 2)  # read from the file's own header
        self.assertEqual(m["logos"]["count"], 3)
        self.assertEqual(self.verify(os.path.join(self.out, "0001"))[0], 0)
        self.assertEqual(self.verify(os.path.join(self.out, "flightwall-release-0001.zip"))[0], 0)

    def test_owners_bin_is_published_when_present(self):
        self.release()
        e = self.manifest(1)["assets"]["owners.bin"]
        self.assertEqual((e["ver"], e["fmt"], e["file"]), (1, 1, "data/owners-1.bin"))
        self.assertTrue(os.path.isfile(os.path.join(self.out, "0001", "data", "owners-1.bin")))
        self.assertEqual(self.verify(os.path.join(self.out, "0001"))[0], 0)

    def test_owners_bin_is_optional(self):
        # It is generated per user and gitignored, so most checkouts will not have it.
        os.unlink(self.path("firmware/data/owners.bin"))
        rc, out, err = self.release()
        self.assertEqual(rc, 0, err)
        self.assertNotIn("owners.bin", self.manifest(1)["assets"])
        self.assertIn("owners.bin not present here", out)
        self.assertEqual(self.verify(os.path.join(self.out, "0001"))[0], 0)

    def test_a_missing_optional_file_is_not_counted_as_a_change(self):
        self.release()
        os.unlink(self.path("firmware/data/owners.bin"))
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("nothing has changed", err)

    def test_a_changed_owners_table_bumps_only_its_version(self):
        self.release()
        self.write_data("owners.bin", b"FWOW" + bytes([1]) + b"more owners")
        self.release()
        m = self.manifest(2)
        self.assertEqual(m["assets"]["owners.bin"]["ver"], 2)
        self.assertEqual(m["assets"]["airports.bin"]["ver"], 1)

    def test_an_owners_file_with_the_wrong_magic_is_refused(self):
        self.write_data("owners.bin", b"FWAP" + bytes([2]) + b"oops")
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("wrong file for owners.bin", err)

    def test_an_unchanged_tree_is_refused_unless_forced(self):
        self.release()
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("nothing has changed", err)
        rc, _, err = self.release("--force")
        self.assertEqual(rc, 0, err)
        m1, m2 = self.manifest(1), self.manifest(2)
        self.assertEqual(m2["seq"], 2)
        self.assertEqual(m1["assets"], m2["assets"])          # versions did not move
        self.assertEqual(m1["firmware"], m2["firmware"])

    def test_only_a_changed_asset_gets_a_new_version(self):
        self.release()
        self.write_data("airports.bin", b"FWAP" + bytes([2]) + b"new airports")
        rc, _, err = self.release()
        self.assertEqual(rc, 0, err)
        m = self.manifest(2)
        self.assertEqual(m["assets"]["airports.bin"]["ver"], 2)
        self.assertEqual(m["assets"]["airports.bin"]["file"], "data/airports-2.bin")
        self.assertEqual(m["assets"]["iata.bin"]["ver"], 1)
        self.assertEqual(m["firmware"]["esp32dev"]["build"], 100)

    def test_a_changed_logo_bumps_the_logo_version_only(self):
        self.release()
        self.write_logo("BAW", b"\x09" * 2048)
        self.release()
        m1, m2 = self.manifest(1), self.manifest(2)
        self.assertEqual(m2["logos"]["ver"], m1["logos"]["ver"] + 1)
        self.assertEqual(m2["assets"], m1["assets"])
        self.assertEqual(self.verify(os.path.join(self.out, "0002"))[0], 0)

    def test_new_firmware_needs_a_higher_build_number(self):
        self.release()
        self.write_firmware(b"\xe9" + b"fw-v2" * 100, 100)      # same build, different bytes
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("not newer", err)
        self.write_firmware(b"\xe9" + b"fw-v2" * 100, 101)
        rc, _, err = self.release()
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.manifest(2)["firmware"]["esp32dev"]["file"], "fw/esp32dev-101.bin")


class BuildGuards(Base):
    def test_dirty_builds_are_refused(self):
        self.write_firmware(b"\xe9" + b"x" * 50, 100, dirty=True)
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("uncommitted", err)
        self.assertEqual(self.release("--allow-dirty")[0], 0)

    def test_a_stale_version_file_is_refused(self):
        self.write_firmware(b"\xe9" + b"x" * 50, 100, stamp_ok=False)
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("does not describe", err)

    def test_an_image_that_is_too_big_or_not_an_image_is_refused(self):
        self.write_firmware(b"\xe9" + b"x" * 1_507_328, 100)
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("slot holds", err)
        self.write_firmware(b"MZ" + b"x" * 50, 100)
        rc, _, err = self.release()
        self.assertIn("0xE9", err)

    def test_a_data_file_with_the_wrong_magic_is_refused(self):
        self.write_data("airports.bin", b"FWIA" + bytes([2]) + b"oops")
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("wrong file for airports.bin", err)

    def test_a_logo_of_the_wrong_size_is_refused(self):
        self.write_logo("XXX", b"\x00" * 100)
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("expected 2048", err)

    def test_a_missing_key_is_a_clear_error(self):
        os.unlink(self.key)
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("keygen", err)

    def test_a_group_readable_key_is_refused(self):
        os.chmod(self.key, 0o644)
        rc, _, err = self.release()
        self.assertEqual(rc, 2)
        self.assertIn("chmod 600", err)

    def test_keygen_will_not_overwrite_a_key(self):
        rc, _, err = quiet(op.main, ["--key", self.key, "keygen"])
        self.assertEqual(rc, 2)
        self.assertIn("refusing to overwrite", err)

    def test_the_key_is_mode_600(self):
        self.assertEqual(os.stat(self.key).st_mode & 0o777, 0o600)


class Verification(Base):
    def setUp(self):
        super().setUp()
        self.release()
        self.rel = os.path.join(self.out, "0001")

    def slurp_abs(self, path, mode="r"):
        with open(path, mode) as f:
            return f.read()

    def slurp(self, rel, mode="r"):
        return self.slurp_abs(os.path.join(self.rel, rel), mode)

    def edit(self, rel, fn):
        p = os.path.join(self.rel, rel)
        with open(p, "rb") as f:
            data = f.read()
        with open(p, "wb") as f:
            f.write(fn(data))

    def test_a_tampered_file_is_caught(self):
        name = self.manifest(1)["firmware"]["esp32dev"]["file"]
        self.edit(name, lambda d: d[:-1] + bytes([d[-1] ^ 1]))
        rc, out, _ = self.verify(self.rel)
        self.assertEqual(rc, 1)
        self.assertIn("SHA-256", out)

    def test_a_tampered_manifest_fails_the_signature(self):
        self.edit("manifest.json", lambda d: d.replace(b'"seq": 1', b'"seq": 9'))
        rc, out, _ = self.verify(self.rel)
        self.assertEqual(rc, 1)
        self.assertIn("SIGNATURE", out)

    def test_a_signature_from_another_key_fails(self):
        other = os.path.join(self.tmp, "other", "key.pem")
        quiet(op.main, ["--key", other, "keygen"])
        manifest = self.slurp("manifest.json", "rb")
        with open(os.path.join(self.rel, "manifest.sig"), "w") as f:
            f.write(op.sign_bytes(other, manifest))
        rc, out, _ = self.verify(self.rel)
        self.assertEqual(rc, 1)
        self.assertIn("SIGNATURE", out)

    def test_the_wrong_public_key_fails(self):
        other = os.path.join(self.tmp, "other", "key.pem")
        quiet(op.main, ["--key", other, "keygen"])
        wrong = os.path.join(self.tmp, "wrong.pem")
        with open(wrong, "w") as f:
            f.write(op.public_pem(other))
        self.assertEqual(self.verify(self.rel, pub=wrong)[0], 1)

    def test_a_missing_logo_is_caught(self):
        for dp, _, fns in os.walk(os.path.join(self.rel, "data", "logos")):
            os.unlink(os.path.join(dp, fns[0]))
            break
        rc, out, _ = self.verify(self.rel)
        self.assertEqual(rc, 1)
        self.assertIn("missing", out)

    def test_a_validly_signed_manifest_that_lies_is_still_caught(self):
        # The signature proves who made the manifest, not that it is right.
        m = self.manifest(1)
        m["assets"]["iata.bin"]["sha256"] = "0" * 64
        mb = (json.dumps(m, indent=2) + "\n").encode()
        with open(os.path.join(self.rel, "manifest.json"), "wb") as f:
            f.write(mb)
        with open(os.path.join(self.rel, "manifest.sig"), "w") as f:
            f.write(op.sign_bytes(self.key, mb))
        rc, out, _ = self.verify(self.rel)
        self.assertEqual(rc, 1)
        self.assertIn("iata.bin", out)

    def test_an_unsafe_file_name_in_a_signed_manifest_is_caught(self):
        m = self.manifest(1)
        m["assets"]["iata.bin"]["file"] = "../../etc/passwd"
        mb = (json.dumps(m, indent=2) + "\n").encode()
        with open(os.path.join(self.rel, "manifest.json"), "wb") as f:
            f.write(mb)
        with open(os.path.join(self.rel, "manifest.sig"), "w") as f:
            f.write(op.sign_bytes(self.key, mb))
        rc, out, _ = self.verify(self.rel)
        self.assertEqual(rc, 1)
        self.assertIn("unsafe", out)

    def test_a_zip_with_a_traversal_name_is_rejected(self):
        bad = os.path.join(self.tmp, "bad.zip")
        with zipfile.ZipFile(bad, "w") as z:
            z.writestr("../evil.txt", "x")
        rc, _, err = self.verify(bad)
        self.assertEqual(rc, 2)
        self.assertIn("unsafe", err)

    def test_the_manifest_is_last_in_the_zip(self):
        with zipfile.ZipFile(os.path.join(self.out, "flightwall-release-0001.zip")) as z:
            names = z.namelist()
        self.assertEqual(names[-2:], ["manifest.json", "manifest.sig"])

    def test_the_signature_is_over_the_exact_manifest_bytes(self):
        mb = self.slurp("manifest.json", "rb")
        sig = self.slurp("manifest.sig")
        pub = self.slurp_abs(self.pub)
        self.assertTrue(op.verify_signature(pub, mb, sig))
        self.assertFalse(op.verify_signature(pub, mb + b" ", sig))


if __name__ == "__main__":
    unittest.main()
