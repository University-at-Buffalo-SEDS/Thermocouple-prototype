"""Compiles the C harnesses in tests/native with the host compiler."""
import functools
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
_DIR = tempfile.TemporaryDirectory(prefix="tc-native-")


@functools.lru_cache(maxsize=None)
def build(name, *sources, includes=(), defines=()):
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        raise unittest.SkipTest("no host C compiler")
    out = Path(_DIR.name) / "-".join((name, *(re.sub(r"\W+", "_", d) for d in defines)))
    cmd = [cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
           "-DSWD_LINK_HOST_TEST", *(f"-I{ROOT / d}" for d in ("Common/Inc", "App/Inc", "HwTest/Inc", "Bootloader", *includes)),
           *(f"-D{d}" for d in defines),
           str(ROOT / "tests/native" / f"{name}.c"), *(str(ROOT / s) for s in sources), "-lm", "-o", str(out)]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode:
        raise AssertionError(result.stderr)
    return out


def run(binary, stdin="", *args):
    r = subprocess.run([str(binary), *args], input=stdin, capture_output=True, text=True, timeout=60)
    if r.returncode:
        raise AssertionError(r.stderr or f"exit {r.returncode}")
    return r.stdout
