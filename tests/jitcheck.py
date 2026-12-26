#!/usr/bin/env python3
"""Запустить одинаковые программы i386 на хосте и в KotelOS, сравнить вывод побайтно.

Нужны Linux x86 с поддержкой i386, кросс-компилятор проекта, образы и Chromium.
    python3 tests/jitcheck.py
    python3 tests/jitcheck.py --v86 build/v86-test jitsse jitx87
"""

import argparse
import difflib
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from run import Suite  # noqa: E402

TESTS = ("jitstos", "jitstring", "jitsse", "jitx87", "jitpf", "jitflags", "jitfn")
FLAGS = {"jitsse": ["-msse2"], "jitfn": ["-fno-inline"]}
CC = ROOT / ".cache/i686-linux-musl-cross/bin/i686-linux-musl-gcc"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--v86", type=Path, default=ROOT / "vendor/v86", help="сборка v86"
    )
    parser.add_argument("tests", nargs="*", metavar="тест", help=", ".join(TESTS))
    args = parser.parse_args()
    tests = args.tests or TESTS
    for name in tests:
        if name not in TESTS:
            parser.error("нет теста " + name)
    with tempfile.TemporaryDirectory(prefix="kt-jit-") as tmp:
        page = Path(tmp) / "jit.html"
        cmd = [
            sys.executable,
            "bundle.py",
            "--bare",
            "--v86",
            args.v86.resolve(),
            "-n",
            "jit",
            "-o",
            page,
        ]
        expected = {}
        for name in tests:
            binary = Path(tmp) / name
            source = ROOT / "tests" / (name + ".c")
            flags = FLAGS.get(name, [])
            subprocess.run(
                [CC, "-O2", "-static", "-s", *flags, "-o", binary, source], check=True
            )
            expected[name] = subprocess.check_output([binary], timeout=60).decode()
            cmd.extend(["--file", binary])
        subprocess.run(cmd, check=True, cwd=ROOT)
        suite = Suite(tmp, None)
        try:
            suite.open(page.as_uri())
            for name in tests:
                actual = suite.ok("/root/" + name, timeout=180)
                if actual != expected[name]:
                    diff = difflib.unified_diff(
                        expected[name].splitlines(True),
                        actual.splitlines(True),
                        "x86",
                        "v86",
                    )
                    raise AssertionError(name + "\n" + "".join(diff))
                print(name, "OK", flush=True)
        finally:
            if suite.c:
                suite.c.close()


if __name__ == "__main__":
    main()
