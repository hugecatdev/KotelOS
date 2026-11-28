"""Цена захода в ядро (tests/kb.c) на нескольких ядрах: python3 tests/kentry.py ЯДРО1 ЯДРО2... [-n 3] [--bundle-py ...]

Для каждого bzImage бандл с kb (bundle.py --kernel), круги со сдвигом порядка (как tests/bench.py), в каждом
круге каждое ядро в свежем headless Chromium: kb один раз для прогрева, второй - замер. В конце медианы и
отношение к первому ядру (меньше 1 - быстрее). --json - сырые числа, --part - только эта часть kb.
--bench - вместо kb нагрузки tests/bench.py (время по часам страницы вокруг exec()), --x - сессии X оттуда же.
"""
import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
sys.path.insert(0, os.path.join(ROOT, "tests"))
import bundle  # noqa: E402
from kprof import build_kb  # noqa: E402
import bench  # noqa: E402


def run(page, part, load=None):
    tmp = tempfile.mkdtemp(dir=os.path.dirname(page))
    c = bundle.Chrome(tmp)
    try:
        c.open("file://" + page)
        t0 = time.time()
        while not c.eval("typeof agentReady !== 'undefined' && agentReady"):
            if time.time() - t0 > 240:
                raise RuntimeError("машина не загрузилась")
            time.sleep(0.05)
        c.eval(bundle.SETTLE % (1000, 60000))
        res = {}
        if load:
            for name, cmd in load:
                r = c.eval("(async () => { const t = performance.now(); const r = await exec(%s); "
                           "return [performance.now() - t, r.code, r.err]; })()" % json.dumps(cmd))
                if r[1]:
                    raise RuntimeError("%s: код %s %s" % (name, r[1], r[2][-300:]))
                res[name + " s"] = round(r[0] / 1000, 3)
            return res
        for k in range(2):
            r = c.eval("exec(%s)" % json.dumps("kb " + part))
            if r["code"]:
                raise RuntimeError("kb: код %s %s" % (r["code"], r["err"]))
        for line in r["out"].splitlines():
            m = re.match(r"(.+?)\s+([\d.]+) (ns|us)$", line)
            if m:
                res[m.group(1).strip() + " " + m.group(3)] = float(m.group(2))
        return res
    finally:
        c.close()
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("kernels", nargs="+")
    ap.add_argument("-n", type=int, default=3)
    ap.add_argument("--part", default="")
    ap.add_argument("--bundle-py", default=os.path.join(ROOT, "bundle.py"))
    ap.add_argument("--json")
    ap.add_argument("--bench", action="store_true", help="нагрузки tests/bench.py вместо kb")
    ap.add_argument("--x", action="store_true", help="сессии X из tests/bench.py")
    a = ap.parse_args()
    load = bench.XLOAD if a.x else bench.LOAD if a.bench else None
    extra = (["--vga", "8", "--no-3d", "--file", os.path.join(ROOT, "tests/bench/xinitrc") + ":/root/.xinitrc"] + bench.XPKGS
             if a.x else bench.PKGS if a.bench else [])
    tmp = tempfile.mkdtemp(prefix="kt-kentry-", dir=os.path.join(ROOT, "build"))
    try:
        kb = build_kb(os.path.join(tmp, "kb"))
        pages = []
        for i, k in enumerate(a.kernels):
            page = os.path.join(tmp, "k%d.html" % i)
            r = subprocess.run([sys.executable, a.bundle_py, "-o", page, "-n", "kentry%d" % i, "--cfg", "boot.mem=256",
                                "--kernel", os.path.abspath(k), "--file", kb + ":/usr/bin/kb"] + extra,
                               cwd=os.path.dirname(a.bundle_py), capture_output=True, text=True)
            if r.returncode:
                sys.exit(r.stdout + r.stderr)
            pages.append(page)
        runs = [[] for _ in pages]
        for n in range(a.n):
            print("круг %d/%d, load %s" % (n + 1, a.n, open("/proc/loadavg").read().split()[0]), flush=True)
            for i in [(j + n) % len(pages) for j in range(len(pages))]:
                r = run(pages[i], a.part, load)
                runs[i].append(r)
                print("  %-24s %s" % (a.kernels[i][-24:], " ".join("%s=%g" % (k.split()[0], v) for k, v in r.items())), flush=True)
        if a.json:
            json.dump({"kernels": a.kernels, "runs": runs}, open(a.json, "w"))
        names = list(runs[0][0])
        med = [{k: statistics.median(x[k] for x in rr) for k in names} for rr in runs]
        w = max(len(k) for k in names)
        print("\nмедианы" + " " * (w - 6) + "".join("  %16s" % os.path.basename(os.path.dirname(os.path.abspath(k)))[:16] for k in a.kernels))
        for k in names:
            print("%-*s" % (w + 1, k) + "  %16g" % med[0][k] + "".join("  %8g (%.2f)" % (m[k], m[k] / med[0][k]) for m in med[1:]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
