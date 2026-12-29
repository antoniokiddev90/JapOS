# JapOS password hashing

Passwords in `/etc/passwd` are stored as salted, iterated SHA-256
hashes, never as plaintext in a fresh system:

```
root:sha256$10000$<salt-hex>$<hash-hex>:0:0:root:/root:/bin/shell
```

The format is `sha256$<iterations>$<salt-hex>$<hash-hex>`:

- iterations: 10000 for passwords set by `passwd` and for the
  built-in accounts
- salt: 16 bytes, hex encoded; `passwd` draws a fresh salt from
  `getrandom` for every password change
- hash: SHA-256 iterated as
  `digest = SHA256(salt || password)`, then
  `digest = SHA256(digest || salt)` repeated until the iteration
  count is reached

The built-in accounts keep their usual passwords (`root`/`root` and
`user`/`user`); only the storage changed. Their salts are fixed,
documented values (`JapOS-root-salt1` and `JapOS-user-salt1`, hex
encoded in the file) because the initrd is built ahead of time.
Change the passwords with `passwd` after installing to get per-system
random salts.

Login verifies the typed password against the stored hash with a
constant-time comparison, and runs the same verification against a
dummy hash for unknown users. A legacy plaintext password field from
an older installed system is still accepted at login so existing
installs keep working; run `passwd` to migrate an account to the
hashed format.

The SHA-256 implementation is JapOS libc code in
`userland/libc/src/sha256.c` with the public header `<sha256.h>`,
shared by the login code, `passwd` and the `pkg` package manager
(package checksum verification). `passwd --hash <password>` prints a
new hashed field with a random salt, for creating accounts by hand.
