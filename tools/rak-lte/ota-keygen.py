#!/usr/bin/env python3
"""Write an ed25519 seed and public key for rak-lte OTA manifests.

Prints the public key and the two paths. Never prints the seed.
The seed file is created with os.open(O_EXCL, 0600) and is not overwritten.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ota_ed25519


def die(msg):
    print("ota-keygen: " + msg, file=sys.stderr)
    sys.exit(1)


def main():
    if len(sys.argv) != 3 or sys.argv[1] != "--out" or not sys.argv[2]:
        die("usage: ota-keygen.py --out <prefix>")
    prefix = sys.argv[2]
    key_path = prefix + ".key"
    pub_path = prefix + ".pub"
    if os.path.exists(key_path) or os.path.exists(pub_path):
        die("refusing to overwrite")
    seed = os.urandom(32)
    pub = ota_ed25519.public_from_seed(seed)
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL
    try:
        fd = os.open(key_path, flags, 0o600)
    except OSError as e:
        die("cannot create seed file (%s)" % e.strerror)
    try:
        os.fchmod(fd, 0o600)
        os.write(fd, (seed.hex() + "\n").encode("ascii"))
    finally:
        os.close(fd)
    try:
        pfd = os.open(pub_path, flags, 0o644)
    except OSError as e:
        try:
            os.remove(key_path)
        except OSError:
            pass
        die("cannot create public key file (%s)" % e.strerror)
    try:
        os.write(pfd, (pub.hex() + "\n").encode("ascii"))
    finally:
        os.close(pfd)
    # Public key and paths only.
    print(pub.hex())
    print(key_path)
    print(pub_path)


if __name__ == "__main__":
    main()
