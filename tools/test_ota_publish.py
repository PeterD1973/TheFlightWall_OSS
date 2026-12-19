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
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import unittest.mock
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


# --------------------------------------------------------------------------- upload

PHP = os.environ.get("FLIGHTWALL_PHP") or shutil.which("php")
SERVER_SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "server")
PASSWORD = "correct horse battery"


class AdminUrl(unittest.TestCase):
    def test_https_is_required_except_on_loopback(self):
        with self.assertRaises(op.PublishError):
            op.admin_base("http://example.com/flightwall/admin/")
        self.assertEqual(op.admin_base("http://127.0.0.1:8080/admin/"), "http://127.0.0.1:8080/admin/")
        self.assertEqual(op.admin_base("http://localhost/"), "http://localhost/admin/")

    def test_the_folder_url_gets_admin_appended(self):
        self.assertEqual(op.admin_base("https://example.com/flightwall"), "https://example.com/flightwall/admin/")
        self.assertEqual(op.admin_base("https://example.com/flightwall/admin"), "https://example.com/flightwall/admin/")

    def test_odd_urls_are_refused(self):
        for bad in ("ftp://example.com/", "example.com", "https://user:pw@example.com/", "https://example.com/?a=b", ""):
            with self.assertRaises(op.PublishError, msg=bad):
                op.admin_base(bad)

    def test_curl_config_values_are_quoted(self):
        self.assertEqual(op._conf('a"b\\c'), '"a\\"b\\\\c"')
        with self.assertRaises(op.PublishError):
            op._conf("two\nlines")


@unittest.skipUnless(PHP and shutil.which("curl"), "needs php and curl (set FLIGHTWALL_PHP to a php binary)")
class Upload(Base):
    """Drives the real PHP admin site, on PHP's built-in web server, with throwaway keys."""

    def setUp(self):
        super().setUp()
        self.app = os.path.join(self.tmp, "app")
        self.live = os.path.join(self.app, "live")
        os.makedirs(self.live)
        shutil.copytree(os.path.join(SERVER_SRC, "src"), os.path.join(self.app, "src"))
        hashed = subprocess.run([PHP, "-n", "-r", f"echo password_hash({PASSWORD!r}, PASSWORD_DEFAULT);"],
                                capture_output=True, text=True, check=True).stdout
        with open(os.path.join(self.app, "config.php"), "w") as f:
            f.write("<?php return [" + ",".join([
                f"'live_dir' => {self.live!r}", f"'admin_hash' => {hashed!r}", "'allow_http' => true",
                f"'public_key_pem' => file_get_contents({self.pub!r})", "'report_key' => 'k3y-for-tests'"]) + "];")
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
        s.close()
        env = dict(os.environ, FLIGHTWALL_APP=self.app)
        self.proc = subprocess.Popen([PHP, "-n", "-d", "extension_dir=", "-S", f"127.0.0.1:{port}",
                                      "-t", os.path.join(SERVER_SRC, "public")], env=env,
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.addCleanup(self.stop)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), 0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        self.url = f"http://127.0.0.1:{port}/admin/"
        self.env = unittest.mock.patch.dict(os.environ, {"FLIGHTWALL_ADMIN_PASSWORD": PASSWORD})
        self.env.start()
        self.addCleanup(self.env.stop)
        rc, _, err = self.release()
        self.assertEqual(rc, 0, err)
        self.zip = os.path.join(self.out, "flightwall-release-0001.zip")

    def stop(self):
        self.proc.terminate()
        self.proc.wait(10)

    def upload(self, *extra, zip_path=None):
        return quiet(op.main, ["upload", zip_path or self.zip, "--server", self.url, *extra])

    def live_seq(self):
        p = os.path.join(self.live, "manifest.json")
        if not os.path.isfile(p):
            return None
        with open(p) as f:
            return json.load(f)["seq"]

    def test_upload_and_publish_makes_the_release_live(self):
        rc, out, err = self.upload("--yes")
        self.assertEqual(rc, 0, out + err)
        self.assertIn("Published release 1", out)
        self.assertIn("Firmware esp32dev", out)
        self.assertEqual(self.live_seq(), 1)
        self.assertTrue(os.path.isfile(os.path.join(self.live, "manifest.sig")))

    def test_declining_leaves_it_staged_and_not_live(self):
        with unittest.mock.patch("builtins.input", return_value="n"), \
                unittest.mock.patch.object(sys.stdin, "isatty", return_value=True):
            rc, out, _ = self.upload()
        self.assertEqual(rc, 1)
        self.assertIn("Not published", out)
        self.assertIsNone(self.live_seq())

    def test_answering_yes_publishes(self):
        with unittest.mock.patch("builtins.input", return_value="y"), \
                unittest.mock.patch.object(sys.stdin, "isatty", return_value=True):
            rc, out, err = self.upload()
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.live_seq(), 1)

    def test_with_no_terminal_and_no_yes_it_does_not_publish(self):
        with unittest.mock.patch.object(sys.stdin, "isatty", return_value=False):
            rc, out, _ = self.upload()
        self.assertEqual(rc, 1)
        self.assertIsNone(self.live_seq())

    def test_a_wrong_password_is_reported(self):
        with unittest.mock.patch.dict(os.environ, {"FLIGHTWALL_ADMIN_PASSWORD": "wrong"}):
            rc, out, err = self.upload("--yes")
        self.assertEqual(rc, 2)
        self.assertIn("sign-in", err)
        self.assertIsNone(self.live_seq())

    def test_a_release_signed_by_another_key_is_rejected_by_the_server(self):
        other = os.path.join(self.tmp, "other", "key.pem")
        self.assertEqual(quiet(op.main, ["--key", other, "keygen"])[0], 0)
        out2 = os.path.join(self.tmp, "releases2")
        rc, _, err = quiet(op.main, ["--key", other, "release", "--root", self.root, "--config", CONFIG,
                                     "--out", out2, "--prev", "none"])
        self.assertEqual(rc, 0, err)
        rc, out, _ = self.upload("--yes", zip_path=os.path.join(out2, "flightwall-release-0001.zip"))
        self.assertEqual(rc, 1)
        self.assertIn("did NOT accept", out)
        self.assertIsNone(self.live_seq())

    def test_publishing_the_same_sequence_twice_is_refused(self):
        self.assertEqual(self.upload("--yes")[0], 0)
        rc, out, _ = self.upload("--yes")
        self.assertEqual(rc, 1)
        self.assertNotIn("Published release", out)
        self.assertEqual(self.live_seq(), 1)

    def test_a_second_release_goes_live_after_the_first(self):
        self.assertEqual(self.upload("--yes")[0], 0)
        self.write_data("airports.bin", b"FWAP" + bytes([2]) + b"changed airports")
        rc, _, err = self.release()
        self.assertEqual(rc, 0, err)
        rc, out, err = self.upload("--yes", zip_path=os.path.join(self.out, "flightwall-release-0002.zip"))
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.live_seq(), 2)

    def test_release_with_upload_builds_then_publishes(self):
        self.write_data("airlines.bin", b"FWAL" + bytes([2]) + b"changed airlines")
        rc, out, err = quiet(op.main, self.args("--upload", self.url, "--yes"))
        self.assertEqual(rc, 0, out + err)
        self.assertIn("Published release 2", out)  # the server shows the seq the zip was signed with
        self.assertEqual(self.live_seq(), 2)

    def test_the_password_never_appears_on_a_command_line(self):
        seen = []
        real = subprocess.run

        def spy(cmd, *a, **kw):
            seen.append(list(cmd))
            return real(cmd, *a, **kw)

        with unittest.mock.patch.object(op.subprocess, "run", spy):
            rc, out, err = self.upload("--yes")
        self.assertEqual(rc, 0, out + err)
        curls = [c for c in seen if c and c[0] == "curl"]
        self.assertTrue(curls)
        for c in curls:
            self.assertEqual(c, ["curl", "--config", "-"])
        self.assertNotIn(PASSWORD, out + err)

    def test_a_missing_zip_is_a_clear_error(self):
        rc, _, err = self.upload("--yes", zip_path=os.path.join(self.tmp, "nope.zip"))
        self.assertEqual(rc, 2)
        self.assertIn("no such file", err)


if __name__ == "__main__":
    unittest.main()
