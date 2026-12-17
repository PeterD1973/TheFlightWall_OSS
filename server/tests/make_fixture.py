"""
Regenerates server/tests/fixtures/: two tiny releases signed by tools/ota_publish.py with a
THROWAWAY key (made in a temp folder and deleted), plus that key's public half. The PHP tests
use them to prove the PHP verifier accepts what the Python tool signs.

    python3 -I server/tests/make_fixture.py      (from the repository root)
"""
import contextlib
import hashlib
import io
import json
import os
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "tools"))
import ota_publish as op  # noqa: E402

OUT = os.path.join(HERE, "fixtures")
MAGICS = {"aircraft": b"FWAC", "airlines": b"FWAL", "airports": b"FWAP", "iata": b"FWIA"}


def put(root, rel, data):
    p = os.path.join(root, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(data)


def firmware(root, image, build):
    put(root, "firmware/.pio/build/esp32dev/firmware.bin", image)
    info = {"bin_sha256": hashlib.sha256(image).hexdigest(), "bin_size": len(image), "build": build,
            "version": f"fixture{build}", "dirty": False, "target": "esp32dev"}
    put(root, "firmware/.pio/build/esp32dev/fw_version.json", json.dumps(info).encode())


def run(*argv):
    with contextlib.redirect_stdout(io.StringIO()):
        rc = op.main(list(argv))
    assert rc in (0, None), argv


def main():
    tmp = tempfile.mkdtemp()
    try:
        root, rels, key = (os.path.join(tmp, "repo"), os.path.join(tmp, "rel"), os.path.join(tmp, "home", "k.pem"))
        run("--key", key, "keygen")
        firmware(root, b"\xe9" + b"fixture-fw-1" * 50, 100)
        for stem, magic in MAGICS.items():
            put(root, f"firmware/data/{stem}.bin", magic + bytes([2]) + stem.encode() * 20)
        put(root, "firmware/data/owners.bin", b"FWOW" + bytes([1]) + b"owners")
        for icao, b in (("AAL", 1), ("BAW", 2), ("RYR", 3)):
            put(root, f"firmware/data/logos/{icao}.bin", bytes([b]) * 2048)
        cfg = os.path.join(REPO, "tools", "ota_assets.json")
        base = ["--key", key, "release", "--root", root, "--config", cfg, "--out", rels]
        run(*base)
        firmware(root, b"\xe9" + b"fixture-fw-2" * 50, 101)
        put(root, "firmware/data/logos/EZY.bin", bytes([4]) * 2048)
        run(*base)
        shutil.rmtree(OUT, ignore_errors=True)
        os.makedirs(OUT)
        for n in (1, 2):
            shutil.copy(os.path.join(rels, f"flightwall-release-{n:04d}.zip"), OUT)
        with open(os.path.join(OUT, "public.pem"), "w") as f:
            f.write(op.public_pem(key))
        print("wrote", sorted(os.listdir(OUT)))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
