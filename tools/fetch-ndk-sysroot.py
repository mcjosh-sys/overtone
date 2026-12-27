#!/usr/bin/env python3
"""Fetch the armeabi-v7a build pieces from the official Android NDK zip.

The phone's effect HAL is a 32-bit process, so the engine must be an ARM32
library. Termux clang can target ARM32 but ships no ARM32 sysroot or
compiler-rt builtins. Those are target files (headers, stub .so files, crt
objects, a builtins archive), so the copies in the linux-x86_64 NDK zip work
with any host compiler.

Instead of downloading the whole 650 MB zip, this reads the zip's central
directory and the wanted members with HTTP range requests. zipfile checks
each member's CRC32 as it is extracted.

Usage: fetch-ndk-sysroot.py OUT_DIR
"""
import io
import os
import sys
import urllib.request
import zipfile

URL = "https://dl.google.com/android/repository/android-ndk-r27c-linux.zip"
TOP = "android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/"
API = "30"  # first_api_level of the phone; the vendor libs target this or newer

WANTED_PREFIXES = (
    TOP + "sysroot/usr/include/",
    TOP + "sysroot/usr/lib/arm-linux-androideabi/" + API + "/",
)
WANTED_FILES = (
    TOP + "sysroot/usr/lib/arm-linux-androideabi/libc++_static.a",
    TOP + "sysroot/usr/lib/arm-linux-androideabi/libc++abi.a",
    TOP + "sysroot/usr/lib/arm-linux-androideabi/libunwind.a",
)
WANTED_SUFFIX = "/lib/linux/libclang_rt.builtins-arm-android.a"

# Other architectures' kernel headers are not needed.
SKIP_INCLUDE_DIRS = ("aarch64-linux-android/", "i686-linux-android/",
                     "x86_64-linux-android/", "riscv64-linux-android/")


class HttpRangeFile(io.RawIOBase):
    """Seekable read-only view of a remote file, fetched in cached blocks."""

    BLOCK = 1 << 20

    def __init__(self, url):
        self.url = url
        req = urllib.request.Request(url, method="HEAD")
        with urllib.request.urlopen(req) as r:
            self.size = int(r.headers["Content-Length"])
        self.pos = 0
        self.cache = {}
        self.fetched = 0

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, off, whence=0):
        if whence == 0:
            self.pos = off
        elif whence == 1:
            self.pos += off
        else:
            self.pos = self.size + off
        return self.pos

    def _block(self, idx):
        if idx not in self.cache:
            start = idx * self.BLOCK
            end = min(start + self.BLOCK, self.size) - 1
            req = urllib.request.Request(self.url, headers={"Range": f"bytes={start}-{end}"})
            with urllib.request.urlopen(req) as r:
                data = r.read()
            self.fetched += len(data)
            if len(self.cache) > 64:
                self.cache.clear()
            self.cache[idx] = data
        return self.cache[idx]

    def read(self, n=-1):
        if n is None or n < 0:
            n = self.size - self.pos
        n = max(0, min(n, self.size - self.pos))
        out = bytearray()
        while n > 0:
            idx, off = divmod(self.pos, self.BLOCK)
            chunk = self._block(idx)[off:off + n]
            out += chunk
            self.pos += len(chunk)
            n -= len(chunk)
        return bytes(out)

    def readinto(self, b):
        data = self.read(len(b))
        b[:len(data)] = data
        return len(data)


def wanted(name):
    if name.endswith("/"):
        return False
    if name in WANTED_FILES or (name.startswith(TOP) and name.endswith(WANTED_SUFFIX)):
        return True
    for p in WANTED_PREFIXES:
        if name.startswith(p):
            rest = name[len(p):]
            return not rest.startswith(SKIP_INCLUDE_DIRS)
    return False


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = os.path.abspath(sys.argv[1])
    f = HttpRangeFile(URL)
    z = zipfile.ZipFile(f)
    members = [i for i in z.infolist() if wanted(i.filename)]
    total = sum(i.file_size for i in members)
    print(f"{len(members)} members, {total / 1e6:.1f} MB uncompressed")
    for i in members:
        rel = i.filename[len(TOP):]
        if "/lib/clang/" in "/" + rel:
            rel = "builtins/" + os.path.basename(rel)
        dest = os.path.join(out, rel)
        if not os.path.realpath(dest).startswith(out + os.sep):
            sys.exit(f"refusing path outside output dir: {i.filename}")
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with z.open(i) as src, open(dest, "wb") as dst:
            dst.write(src.read())
    print(f"done, fetched {f.fetched / 1e6:.1f} MB over the network")


if __name__ == "__main__":
    main()
