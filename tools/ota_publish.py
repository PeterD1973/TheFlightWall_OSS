#!/usr/bin/env python3
"""
Build, sign and verify a FlightWall OTA release.   See docs/OTA-PLAN.md sections 3-4 and 6a.

  ota_publish.py keygen                 make the signing key pair (once)
  ota_publish.py pubkey                 print the public half (goes into the firmware)
  ota_publish.py release                build + sign + self-verify a release, and zip it
  ota_publish.py verify RELEASE         check a release folder or zip against a public key
  ota_publish.py upload ZIP --server URL   upload a zip to the admin site, show the check, publish on a yes

THE TRUST MODEL, IN ONE PARAGRAPH. A release is a folder holding a manifest.json
and the files it names. manifest.sig is an ECDSA P-256 signature (made with
`openssl dgst -sha256 -sign`, base64 of the DER) over the EXACT BYTES of
manifest.json. The manifest carries the SHA-256 and size of every other file, so
one signature covers the firmware, every data table and the logo index. The web
host never sees the private key: you build and sign here, then upload the zip, and
the PHP admin page only VERIFIES it. A device accepts nothing the signature does
not cover, whatever the network or the host does to the bytes.

KEY. Default ~/.flightwall/ota-signing-key.pem (mode 600; override with --key or
$FLIGHTWALL_SIGNING_KEY). Back it up somewhere offline: losing it means every wall
needs a cable. The public half is compiled into the firmware (phase 2).

STATE. Versions are decided against the previous manifest: an asset whose bytes
are unchanged keeps its version, a changed one goes up by one, and `seq` goes up by
one on every release. The previous manifest is the highest-seq release already in
--out, or one named by --prev (a manifest file, or the site's URL, which is fetched
and verified). Use --prev <site url> when building from a machine that has no
history.

UPLOAD. `upload` (or `release --upload URL`) drives the same admin pages a browser would: sign in,
upload the zip, read the server's own verification, and press Publish only on your yes (or --yes).
The admin password comes from $FLIGHTWALL_ADMIN_PASSWORD or a prompt, and is handed to `curl` on its
standard input, so it never appears in a process list or a file. HTTPS only (loopback may use http, for tests).
It never sees the signing key; the server re-verifies everything against the public key it holds.

Only needs Python 3, the `openssl` command (LibreSSL on macOS is fine) and `curl` for --upload.
"""
import argparse
import base64
import datetime
import getpass
import hashlib
import html
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import urllib.parse
import zipfile

FORMAT = 1
DEFAULT_KEY = os.path.expanduser("~/.flightwall/ota-signing-key.pem")
HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_ROOT = os.path.dirname(HERE)
DEFAULT_CONFIG = os.path.join(HERE, "ota_assets.json")
DEFAULT_OUT = os.path.join(DEFAULT_ROOT, "dist", "ota", "releases")

# The server applies the same rule to every name it accepts (docs/OTA-PLAN.md 6a).
SAFE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.\-/]*$")
LOGO_NAME = re.compile(r"^[A-Za-z0-9]{2,8}$")
HEX64 = re.compile(r"^[0-9a-f]{64}$")
LOGO_PATH_TEMPLATE = "data/logos/{icao}.{h12}.bin"


class PublishError(Exception):
    """Something a human must fix before a release can be made."""


# --------------------------------------------------------------------------- helpers

def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


def read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


def safe_name(name):
    return bool(name) and len(name) <= 128 and ".." not in name and bool(SAFE_NAME.match(name))


def run_openssl(*args, check=True):
    try:
        return subprocess.run(["openssl", *args], check=check, capture_output=True)
    except FileNotFoundError:
        raise PublishError("the `openssl` command is not installed")
    except subprocess.CalledProcessError as e:
        raise PublishError("openssl failed: " + e.stderr.decode(errors="replace").strip())


def check_key_file(key):
    if not os.path.isfile(key):
        raise PublishError(f"no signing key at {key} (make one with: ota_publish.py keygen)")
    if os.stat(key).st_mode & 0o077:
        raise PublishError(f"{key} is readable by others; run: chmod 600 '{key}'")


def public_pem(key):
    return run_openssl("ec", "-in", key, "-pubout").stdout.decode()


def sign_bytes(key, data):
    """Base64 DER ECDSA-P256-SHA256 signature of `data`, via the openssl CLI."""
    with tempfile.TemporaryDirectory() as td:
        msg = os.path.join(td, "m")
        sig = os.path.join(td, "s")
        with open(msg, "wb") as f:
            f.write(data)
        run_openssl("dgst", "-sha256", "-sign", key, "-out", sig, msg)
        return base64.b64encode(read_bytes(sig)).decode()


def verify_signature(pub_pem_text, data, sig_b64):
    try:
        der = base64.b64decode(sig_b64.strip(), validate=True)
    except Exception:
        return False
    with tempfile.TemporaryDirectory() as td:
        pub = os.path.join(td, "p")
        msg = os.path.join(td, "m")
        sig = os.path.join(td, "s")
        with open(pub, "w") as f:
            f.write(pub_pem_text)
        with open(msg, "wb") as f:
            f.write(data)
        with open(sig, "wb") as f:
            f.write(der)
        r = run_openssl("dgst", "-sha256", "-verify", pub, "-signature", sig, msg, check=False)
        return r.returncode == 0


def load_config(path):
    with open(path) as f:
        return json.load(f)


# --------------------------------------------------------------------------- keygen / pubkey

def cmd_keygen(args):
    key = args.key
    if os.path.exists(key):
        raise PublishError(f"{key} already exists; refusing to overwrite a signing key")
    d = os.path.dirname(key)
    os.makedirs(d, mode=0o700, exist_ok=True)
    # Create the file mode 600 BEFORE anything is written to it: a key briefly
    # world-readable is a key that was world-readable.
    fd = os.open(key, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    os.close(fd)
    try:
        run_openssl("ecparam", "-genkey", "-name", "prime256v1", "-noout", "-out", key)
    except Exception:
        os.unlink(key)
        raise
    print(f"private key written to {key} (mode 600)")
    print("BACK IT UP OFFLINE. Losing it means every wall needs a cable to be re-keyed.\n")
    print("public key (to be compiled into the firmware):\n")
    print(public_pem(key))


def cmd_pubkey(args):
    check_key_file(args.key)
    sys.stdout.write(public_pem(args.key))


# --------------------------------------------------------------------------- previous release

def find_prev_in_dir(out_dir):
    best = None
    if os.path.isdir(out_dir):
        for name in os.listdir(out_dir):
            mp = os.path.join(out_dir, name, "manifest.json")
            if os.path.isfile(mp):
                try:
                    m = json.loads(read_bytes(mp))
                except ValueError:
                    continue
                if best is None or m.get("seq", 0) > best.get("seq", 0):
                    best = m
    return best


def fetch_prev_from_url(url, pub_text):
    """Fetch and VERIFY the live manifest (curl: python's own HTTPS has no CA bundle here)."""
    base = url.rstrip("/")
    with tempfile.TemporaryDirectory() as td:
        got = {}
        for name in ("manifest.json", "manifest.sig"):
            p = os.path.join(td, name)
            r = subprocess.run(["curl", "-fsS", "--max-time", "20", "-o", p, f"{base}/{name}"],
                               capture_output=True)
            if r.returncode != 0:
                raise PublishError(f"could not fetch {base}/{name}: {r.stderr.decode().strip()}")
            got[name] = read_bytes(p)
        if not verify_signature(pub_text, got["manifest.json"], got["manifest.sig"].decode()):
            raise PublishError(f"the manifest at {base} does not verify against your key; "
                               "refusing to build on it")
        return json.loads(got["manifest.json"])


def load_prev(spec, out_dir, pub_text):
    if spec == "none":
        return None
    if spec:
        if re.match(r"^https?://", spec):
            return fetch_prev_from_url(spec, pub_text)
        return json.loads(read_bytes(spec))
    return find_prev_in_dir(out_dir)


# --------------------------------------------------------------------------- building

def firmware_entry(target, tcfg, root, prev_fw, args):
    """Returns (manifest entry, source bin path) for one target."""
    bin_path = os.path.join(root, tcfg["bin"])
    info_path = os.path.join(os.path.dirname(bin_path), "fw_version.json")
    if not os.path.isfile(bin_path):
        raise PublishError(f"no firmware at {bin_path}; build it first (cd firmware && pio run -e {target})")
    if not os.path.isfile(info_path):
        raise PublishError(f"no {info_path} beside the image; rebuild so the build stamps it")
    info = json.loads(read_bytes(info_path))
    image = read_bytes(bin_path)

    # The version comes from the file the BUILD wrote, never from git now. Check it
    # still describes this exact binary.
    if info.get("bin_sha256") != sha256_bytes(image) or info.get("bin_size") != len(image):
        raise PublishError(f"{info_path} does not describe {bin_path}; rebuild so they match")
    if info.get("target") != target:
        raise PublishError(f"image was built for '{info.get('target')}', not '{target}'")
    if info.get("dirty") and not args.allow_dirty:
        raise PublishError("this image was built from uncommitted changes; commit and rebuild "
                           "(--allow-dirty exists for tests only)")
    if image[:1] != b"\xe9":
        raise PublishError(f"{bin_path} does not start with the ESP32 image magic 0xE9")
    if len(image) > tcfg["max_size"]:
        raise PublishError(f"firmware is {len(image)} bytes; an OTA slot holds {tcfg['max_size']}")

    build = int(info["build"])
    sha = sha256_bytes(image)
    if prev_fw:
        if prev_fw.get("sha256") == sha:
            return dict(prev_fw), bin_path, False  # unchanged: keep the old entry as is
        if build <= int(prev_fw["build"]):
            raise PublishError(f"firmware build {build} is not newer than the published build "
                               f"{prev_fw['build']} (commit your change, then rebuild)")
    entry = {
        "build": build,
        "version": info["version"],
        "min_prev_build": int(args.min_prev_build if args.min_prev_build is not None
                              else tcfg.get("min_prev_build", 0)),
        "file": f"fw/{target}-{build}.bin",
        "size": len(image),
        "sha256": sha,
    }
    return entry, bin_path, True


def asset_entry(name, acfg, root, prev_asset):
    src = os.path.join(root, acfg["src"])
    if not os.path.isfile(src):
        raise PublishError(f"missing data file {src}")
    data = read_bytes(src)
    magic = acfg["magic"].encode()
    if len(data) < 5 or data[:4] != magic:
        raise PublishError(f"{src} does not start with {acfg['magic']}; wrong file for {name}")
    sha = sha256_bytes(data)
    if prev_asset and prev_asset.get("sha256") == sha and prev_asset.get("fmt") == data[4] \
            and prev_asset.get("min_fw") == acfg.get("min_fw", 0):
        return dict(prev_asset), src
    ver = (prev_asset["ver"] + 1) if prev_asset else 1
    stem, ext = os.path.splitext(name)
    return {
        "ver": ver,
        "fmt": data[4],  # the table's own version byte, read from its header
        "min_fw": int(acfg.get("min_fw", 0)),
        "file": f"data/{stem}-{ver}{ext}",
        "size": len(data),
        "sha256": sha,
    }, src


def logo_set(lcfg, root):
    """{ICAO: bytes} for every logo, validated."""
    d = os.path.join(root, lcfg["dir"])
    if not os.path.isdir(d):
        raise PublishError(f"no logo folder at {d}")
    out = {}
    for fn in sorted(os.listdir(d)):
        if not fn.endswith(".bin"):
            continue
        icao = fn[:-4]
        if not LOGO_NAME.match(icao):
            raise PublishError(f"logo file name '{fn}' is not a plain operator code")
        data = read_bytes(os.path.join(d, fn))
        if len(data) != lcfg["bytes"]:
            raise PublishError(f"logo {fn} is {len(data)} bytes, expected {lcfg['bytes']}")
        out[icao] = data
    if not out:
        raise PublishError(f"no logos found in {d}")
    return out


def logo_index_bytes(logos):
    """One line per logo: `ICAO <first 32 hex of its SHA-256>`. Sorted, so equal sets give equal bytes."""
    lines = ["flightwall-logos 1"]
    for icao in sorted(logos):
        lines.append(f"{icao} {sha256_bytes(logos[icao])[:32]}")
    return ("\n".join(lines) + "\n").encode()


def build_release(args):
    root = os.path.abspath(args.root)
    cfg = load_config(args.config)
    check_key_file(args.key)
    pub = public_pem(args.key)
    prev = load_prev(args.prev, args.out, pub)
    prev = prev or {"seq": 0, "firmware": {}, "assets": {}, "logos": None}

    files = {}   # name inside the release -> bytes
    manifest = {
        "format": FORMAT,
        "seq": int(prev["seq"]) + 1,
        "issued": datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0)
        .strftime("%Y-%m-%dT%H:%M:%SZ"),
        "channel": args.channel or cfg.get("channel", "stable"),
        "firmware": {},
        "assets": {},
    }
    changes = []   # things that differ from the previous release
    notes = []     # worth printing, but not a change

    for target, tcfg in cfg["targets"].items():
        entry, bin_path, changed = firmware_entry(target, tcfg, root, prev["firmware"].get(target), args)
        manifest["firmware"][target] = entry
        files[entry["file"]] = read_bytes(bin_path)
        if changed:
            changes.append(f"firmware {target}: build {entry['build']} ({entry['version']})")

    for name, acfg in cfg["assets"].items():
        if acfg.get("optional") and not os.path.isfile(os.path.join(root, acfg["src"])):
            # e.g. owners.bin, which only exists where someone generated it. Left out of
            # the manifest, so devices keep whatever copy they already have.
            skipped = f"{name} not present here; left out of this release"
            if name in prev["assets"]:
                skipped += " (the previous release had it)"
            notes.append(skipped)
            continue
        entry, src = asset_entry(name, acfg, root, prev["assets"].get(name))
        manifest["assets"][name] = entry
        files[entry["file"]] = read_bytes(src)
        if entry != prev["assets"].get(name):
            changes.append(f"{name}: version {entry['ver']}")

    logos = logo_set(cfg["logos"], root)
    index = logo_index_bytes(logos)
    index_sha = sha256_bytes(index)
    pl = prev.get("logos")
    if pl and pl["index"]["sha256"] == index_sha:
        lver = pl["ver"]
        index_file = pl["index"]["file"]
    else:
        lver = (pl["ver"] + 1) if pl else 1
        index_file = f"data/logos-{lver}.idx"
        changes.append(f"logos: version {lver} ({len(logos)} logos)")
    manifest["logos"] = {
        "ver": lver,
        "count": len(logos),
        "bytes": cfg["logos"]["bytes"],
        "path": LOGO_PATH_TEMPLATE,
        "index": {"file": index_file, "size": len(index), "sha256": index_sha},
    }
    files[index_file] = index
    for icao, data in logos.items():
        files[LOGO_PATH_TEMPLATE.format(icao=icao, h12=sha256_bytes(data)[:12])] = data

    if not changes and prev["seq"] > 0 and not args.force:
        raise PublishError("nothing has changed since the last release (use --force to publish anyway)")

    manifest_bytes = (json.dumps(manifest, indent=2) + "\n").encode()
    sig = sign_bytes(args.key, manifest_bytes)

    rel_dir = os.path.join(args.out, f"{manifest['seq']:04d}")
    if os.path.exists(rel_dir):
        raise PublishError(f"{rel_dir} already exists")
    os.makedirs(rel_dir)
    try:
        for name, data in files.items():
            assert safe_name(name), name
            p = os.path.join(rel_dir, name)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(data)
        with open(os.path.join(rel_dir, "manifest.json"), "wb") as f:
            f.write(manifest_bytes)
        with open(os.path.join(rel_dir, "manifest.sig"), "w") as f:
            f.write(sig)

        # Check what was just written, from the files on disk, with the PUBLIC key.
        problems = verify_dir(rel_dir, pub)
        if problems:
            raise PublishError("release failed its own verification:\n  " + "\n  ".join(problems))
    except Exception:
        shutil.rmtree(rel_dir, ignore_errors=True)
        raise

    zip_path = os.path.join(args.out, f"flightwall-release-{manifest['seq']:04d}.zip")
    make_zip(rel_dir, zip_path)
    return manifest, rel_dir, zip_path, changes, notes


def make_zip(rel_dir, zip_path):
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as z:
        # manifest last, mirroring how the server publishes: the manifest is the commit.
        names = []
        for dp, _, fns in os.walk(rel_dir):
            for fn in fns:
                names.append(os.path.relpath(os.path.join(dp, fn), rel_dir))
        names.sort(key=lambda n: (n in ("manifest.json", "manifest.sig"), n))
        for n in names:
            z.write(os.path.join(rel_dir, n), n)


def cmd_release(args):
    manifest, rel_dir, zip_path, changes, notes = build_release(args)
    print(f"release {manifest['seq']:04d} ({manifest['channel']}) built and verified")
    for c in changes or ["(unchanged contents; --force)"]:
        print("  changed:", c)
    for n in notes:
        print("  note:", n)
    for t, e in manifest["firmware"].items():
        print(f"  firmware {t}: build {e['build']}, {e['size']} bytes")
    print(f"  folder: {rel_dir}")
    print(f"  zip:    {zip_path} ({os.path.getsize(zip_path)} bytes)")
    if getattr(args, "upload", None):
        print()
        return cmd_upload_zip(zip_path, args.upload, yes=args.yes)
    print("\nUpload the zip on the admin page (or: ota_publish.py upload ZIP --server URL), "
          "review the verification, then press Publish.")
    return 0


# --------------------------------------------------------------------------- verifying

def verify_dir(rel_dir, pub_text):
    """Return a list of problems (empty means the release is sound). Trusts nothing but the key."""
    problems = []

    def need(path):
        p = os.path.join(rel_dir, path)
        return p if os.path.isfile(p) else None

    mp, sp = need("manifest.json"), need("manifest.sig")
    if not mp or not sp:
        return ["manifest.json or manifest.sig is missing"]
    mbytes = read_bytes(mp)
    if not verify_signature(pub_text, mbytes, read_bytes(sp).decode(errors="replace")):
        return ["SIGNATURE DOES NOT VERIFY against this public key"]
    try:
        m = json.loads(mbytes)
    except ValueError as e:
        return [f"manifest.json is not valid JSON: {e}"]

    if m.get("format") != FORMAT:
        problems.append(f"unsupported manifest format {m.get('format')!r}")
    if not isinstance(m.get("seq"), int) or m["seq"] < 1:
        problems.append("seq must be a positive integer")

    def check_file(label, entry):
        name = entry.get("file", "")
        if not safe_name(name):
            problems.append(f"{label}: unsafe file name {name!r}")
            return None
        p = os.path.join(rel_dir, name)
        if not os.path.isfile(p):
            problems.append(f"{label}: {name} is missing")
            return None
        data = read_bytes(p)
        if len(data) != entry.get("size"):
            problems.append(f"{label}: {name} is {len(data)} bytes, manifest says {entry.get('size')}")
        if not HEX64.match(str(entry.get("sha256", ""))) or sha256_bytes(data) != entry["sha256"]:
            problems.append(f"{label}: {name} does not match its SHA-256")
        return data

    for target, e in (m.get("firmware") or {}).items():
        data = check_file(f"firmware {target}", e)
        if data is not None and data[:1] != b"\xe9":
            problems.append(f"firmware {target}: not an ESP32 image")
        if not isinstance(e.get("build"), int):
            problems.append(f"firmware {target}: build must be an integer")
    for name, e in (m.get("assets") or {}).items():
        if not safe_name(name):
            problems.append(f"asset name {name!r} is unsafe")
        data = check_file(f"asset {name}", e)
        if data is not None and (len(data) < 5 or data[4] != e.get("fmt")):
            problems.append(f"asset {name}: header version does not match fmt {e.get('fmt')}")

    lg = m.get("logos")
    if lg and lg.get("path") != LOGO_PATH_TEMPLATE:
        problems.append(f"logos: unexpected path template {lg.get('path')!r}")
        lg = None  # never format() a template the manifest chose
    if lg:
        idx = check_file("logo index", lg.get("index", {}))
        if idx is not None:
            lines = idx.decode(errors="replace").splitlines()
            if not lines or lines[0] != "flightwall-logos 1":
                problems.append("logo index: bad header line")
            body = lines[1:]
            if len(body) != lg.get("count"):
                problems.append(f"logo index lists {len(body)} logos, manifest says {lg.get('count')}")
            for line in body:
                parts = line.split(" ")
                if len(parts) != 2 or not LOGO_NAME.match(parts[0]) or not re.match(r"^[0-9a-f]{32}$", parts[1]):
                    problems.append(f"logo index: bad line {line!r}")
                    continue
                p = os.path.join(rel_dir, lg["path"].format(icao=parts[0], h12=parts[1][:12]))
                if not os.path.isfile(p):
                    problems.append(f"logo {parts[0]}: file is missing")
                else:
                    d = read_bytes(p)
                    if len(d) != lg.get("bytes") or sha256_bytes(d)[:32] != parts[1]:
                        problems.append(f"logo {parts[0]}: does not match the index")
    return problems


def cmd_verify(args):
    if args.pubkey:
        pub = open(args.pubkey).read()
    else:
        check_key_file(args.key)
        pub = public_pem(args.key)
    src = args.release
    tmp = None
    try:
        if os.path.isfile(src) and src.endswith(".zip"):
            tmp = tempfile.mkdtemp()
            with zipfile.ZipFile(src) as z:
                for n in z.namelist():
                    if not safe_name(n):
                        raise PublishError(f"zip contains an unsafe name {n!r}")
                z.extractall(tmp)
            src = tmp
        problems = verify_dir(src, pub)
    finally:
        if tmp:
            shutil.rmtree(tmp, ignore_errors=True)
    if problems:
        print("NOT OK:")
        for p in problems:
            print("  -", p)
        return 1
    print("OK: signature verifies and every file matches the manifest")
    return 0


# --------------------------------------------------------------------------- uploading

LOOPBACK = ("localhost", "127.0.0.1", "::1", "[::1]")


def admin_base(server):
    """Normalise the admin URL: https only (loopback may use http, for tests); ends in /admin/."""
    u = urllib.parse.urlsplit(server.strip())
    host = (u.hostname or "").lower()
    if u.scheme not in ("http", "https") or not host:
        raise PublishError(f"--server must be a web address like https://example.com/flightwall/admin/ (got {server!r})")
    if u.scheme == "http" and host not in LOOPBACK:
        raise PublishError("the admin site is HTTPS only; refusing to send a password over plain http")
    if u.username or u.password or u.query or u.fragment:
        raise PublishError("--server must not contain a user name, password, query or fragment")
    path = u.path if u.path.endswith("/") else u.path + "/"
    if not path.endswith("/admin/"):
        path += "admin/"
    return urllib.parse.urlunsplit((u.scheme, u.netloc, path, "", ""))


def _conf(value):
    """Quote a value for a curl config file."""
    if any(ord(c) < 32 for c in value):
        raise PublishError("a value contains a control character")
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


class Admin:
    """A signed-in admin session, driven through curl (python3 here has no CA bundle, curl does).

    Every request's options go to curl on standard input, so the password never reaches argv."""

    def __init__(self, base, tmp):
        self.base = base
        self.jar = os.path.join(tmp, "cookies")
        self.tmp = tmp
        self.n = 0

    def request(self, url, fields=None, zip_path=None):
        """One request, redirects NOT followed. Returns (status, location, body_text)."""
        self.n += 1
        body = os.path.join(self.tmp, f"body{self.n}")
        hdr = os.path.join(self.tmp, f"hdr{self.n}")
        conf = ["silent", "show-error", 'max-time = "300"', 'proto = "=http,https"',
                f"url = {_conf(url)}", f"output = {_conf(body)}", f"dump-header = {_conf(hdr)}",
                f"cookie = {_conf(self.jar)}", f"cookie-jar = {_conf(self.jar)}",
                'user-agent = "flightwall-ota-publish"']
        for k, v in (fields or {}).items():
            conf.append(f"form-string = {_conf(k + '=' + v)}")
        if zip_path:
            conf.append(f"form = {_conf('zip=@' + zip_path + ';type=application/zip;filename=release.zip')}")
        try:
            r = subprocess.run(["curl", "--config", "-"], input="\n".join(conf) + "\n",
                               capture_output=True, text=True, timeout=330)
        except FileNotFoundError:
            raise PublishError("curl is not installed")
        except subprocess.TimeoutExpired:
            raise PublishError("the server did not answer in time")
        if r.returncode != 0:
            raise PublishError("could not reach the server: " + (r.stderr.strip().splitlines() or ["curl failed"])[-1])
        with open(hdr, errors="replace") as f:
            head = f.read()
        blocks = [b for b in re.split(r"\r?\n\r?\n", head) if b.strip().startswith("HTTP/")]
        lines = (blocks[-1] if blocks else "").splitlines()
        status = int(lines[0].split()[1]) if lines and len(lines[0].split()) > 1 else 0
        loc = next((ln.split(":", 1)[1].strip() for ln in lines if ln.lower().startswith("location:")), None)
        with open(body, "rb") as f:
            text = f.read().decode("utf-8", "replace")
        os.unlink(body)
        return status, loc, text

    def follow(self, status, loc, text, url):
        """Follow redirects by hand (303 -> GET), and only within this site."""
        for _ in range(5):
            if status not in (301, 302, 303, 307, 308) or not loc:
                break
            nxt = urllib.parse.urljoin(url, loc)
            if urllib.parse.urlsplit(nxt).netloc != urllib.parse.urlsplit(self.base).netloc:
                raise PublishError("the server redirected somewhere else; stopping")
            url = nxt
            status, loc, text = self.request(url)
        return status, text, url

    def login(self, password):
        status, loc, text = self.request(self.base, {"act": "login", "password": password})
        if status != 303:
            m = re.search(r'<p class="bad">(.*?)</p>', text, re.S)
            if status == 200 and m:
                raise PublishError("sign-in refused: " + _plain(m.group(1)))
            raise PublishError(f"sign-in failed (HTTP {status}); is --server the admin address?")

    def upload_page(self, token=None):
        url = self.base + "?p=upload" + ("&t=" + urllib.parse.quote(token) if token else "")
        status, loc, text = self.request(url)
        if status != 200:
            raise PublishError(f"the upload page answered HTTP {status}")
        return text, url


def _plain(fragment):
    return html.unescape(re.sub(r"<[^>]+>", " ", fragment)).replace("\xa0", " ").strip()


def _csrf(text):
    m = re.search(r'name="csrf" value="([0-9A-Za-z]+)"', text)
    if not m:
        raise PublishError("could not find the form token on the page (not signed in?)")
    return m.group(1)


def _flash(text):
    m = re.search(r'<div class="box flash">(.*?)</div>', text, re.S)
    return _plain(m.group(1)) if m else ""


def _problems(text):
    return [_plain(x) for x in re.findall(r"<li>(.*?)</li>", text, re.S)]


def cmd_upload_zip(zip_path, server, yes=False, password=None, ask=None):
    """Sign in, upload, show the server's verification, publish on a yes. Returns an exit code."""
    base = admin_base(server)
    if not os.path.isfile(zip_path):
        raise PublishError(f"{zip_path}: no such file")
    if password is None:
        password = os.environ.get("FLIGHTWALL_ADMIN_PASSWORD")
    if not password:
        if not sys.stdin.isatty():
            raise PublishError("set FLIGHTWALL_ADMIN_PASSWORD (there is no terminal to ask on)")
        password = getpass.getpass("Admin password: ")
    tmp = tempfile.mkdtemp()
    os.chmod(tmp, 0o700)
    try:
        sess = Admin(base, tmp)
        print(f"signing in at {base}")
        sess.login(password)
        password = None
        page, _ = sess.upload_page()
        csrf = _csrf(page)
        staged = os.path.join(tmp, "release.zip")
        shutil.copyfile(zip_path, staged)
        print(f"uploading {os.path.basename(zip_path)} ({os.path.getsize(zip_path)} bytes)")
        status, loc, text = sess.request(base + "?p=upload", {"act": "upload", "csrf": csrf}, staged)
        status, text, url = sess.follow(status, loc, text, base + "?p=upload")
        if status == 403:
            raise PublishError("the server refused the form (expired token?)")
        m = re.search(r'name="token" value="([0-9A-Za-z]+)"', text)
        ready = "Ready to publish" in text
        if not m or not ready:
            print("The server did NOT accept this release; nothing was changed.")
            note = _flash(text)
            if note:
                print("  " + note)
            for p in _problems(text):
                print("  -", p)
            return 1
        token = m.group(1)
        print("The server verified the release:")
        for ln in re.findall(r"<tr><th>(.*?)</th><td>(.*?)</td></tr>", text, re.S):
            print(f"  {_plain(ln[0]):<22} {_plain(ln[1])}")
        if not yes:
            ask = ask or (lambda q: sys.stdin.isatty() and input(q).strip().lower() in ("y", "yes"))
            if not ask("Publish it now? [y/N] "):
                print(f"Not published. It stays staged on the server: {url}")
                return 1
        csrf = _csrf(text)
        status, loc, text = sess.request(base, {"act": "publish", "csrf": csrf, "token": token})
        status, text, url = sess.follow(status, loc, text, base)
        note = _flash(text)
        if note.startswith("Published release"):
            print(note)
            return 0
        print("NOT published." + (" " + note if note else ""))
        return 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def cmd_upload(args):
    return cmd_upload_zip(args.zip, args.server, yes=args.yes)


# --------------------------------------------------------------------------- main

def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("--key", default=os.environ.get("FLIGHTWALL_SIGNING_KEY", DEFAULT_KEY),
                    help="private signing key (default %(default)s)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("keygen", help="create the signing key pair")
    sub.add_parser("pubkey", help="print the public key")

    r = sub.add_parser("release", help="build, sign and verify a release")
    r.add_argument("--root", default=DEFAULT_ROOT, help="repository root")
    r.add_argument("--config", default=DEFAULT_CONFIG)
    r.add_argument("--out", default=DEFAULT_OUT, help="where releases are written (and the previous one is found)")
    r.add_argument("--prev", default=None,
                   help="previous manifest: a file, the site URL, or 'none' (default: newest in --out)")
    r.add_argument("--channel", default=None)
    r.add_argument("--min-prev-build", type=int, default=None,
                   help="oldest build allowed to update straight to this firmware")
    r.add_argument("--allow-dirty", action="store_true", help="tests only")
    r.add_argument("--force", action="store_true", help="publish even if nothing changed")
    r.add_argument("--upload", metavar="URL", default=None,
                   help="then upload the zip to this admin site and offer to publish it")
    r.add_argument("--yes", action="store_true", help="with --upload: publish without asking")

    u = sub.add_parser("upload", help="upload a release zip to the admin site and publish it")
    u.add_argument("zip")
    u.add_argument("--server", required=True, help="the site, e.g. https://www.example.com/flightwall/admin/")
    u.add_argument("--yes", action="store_true", help="publish without asking")

    v = sub.add_parser("verify", help="verify a release folder or zip")
    v.add_argument("release")
    v.add_argument("--pubkey", default=None, help="public key file (default: derived from --key)")

    args = ap.parse_args(argv)
    try:
        if args.cmd == "keygen":
            cmd_keygen(args)
        elif args.cmd == "pubkey":
            cmd_pubkey(args)
        elif args.cmd == "release":
            return cmd_release(args)
        elif args.cmd == "upload":
            return cmd_upload(args)
        else:
            return cmd_verify(args)
    except PublishError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
