<?php
/*
 * The release-signing PUBLIC key. Must be identical to kOtaSigningPublicKeyPem in
 * firmware/config/OtaSigningKey.h (tests/run.php checks that they match).
 * A public key is not a secret; the private half never leaves your Mac.
 * config.php may override this with 'public_key_pem'.
 */
return '-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE04qdwql+l0v5OLZwx/9Kh/EpbrfE
xGKgcMpgBYZewvFIT95O3/w1VGdsfqWN3+Br0lNS8YyFUDIdFSlsJV5Ejg==
-----END PUBLIC KEY-----
';
