/*
Purpose: The PUBLIC half of the OTA signing key.

Safe to commit and safe to publish: it can only VERIFY.  The private half never
enters this repository; it lives where tools/ota_publish.py looks for it
(~/.flightwall/ota-signing-key.pem, mode 600) and in an offline backup.

Every OTA release is a manifest.json plus a detached signature, manifest.sig: ECDSA
P-256 over the SHA-256 of the manifest's exact bytes, base64 of the DER, as made by
`openssl dgst -sha256 -sign` and checked on the device with mbedtls_pk_verify().
The manifest carries the hash of every other file, so this one key vouches for the
firmware, the lookup tables and the logos.  See docs/OTA-PLAN.md.

NOT USED YET: nothing includes this file until phase 2 (device-side verification).
It is committed now so the key is recorded with the project from the start.

ROTATION: replacing this key means flashing over a cable, because an image signed
by a new key cannot be verified by a device that only knows the old one.  The plan
(docs/OTA-PLAN.md section 2, gap 2) is to compile in a second, offline backup key in
phase 2, so a key change need not strand any wall.  Until then this is the only key.

Generated 2026-12-17.  Re-derive it any time from the private key with:
    python3 tools/ota_publish.py pubkey
*/
#pragma once

static const char *kOtaSigningPublicKeyPem =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE04qdwql+l0v5OLZwx/9Kh/EpbrfE\n"
    "xGKgcMpgBYZewvFIT95O3/w1VGdsfqWN3+Br0lNS8YyFUDIdFSlsJV5Ejg==\n"
    "-----END PUBLIC KEY-----\n";
