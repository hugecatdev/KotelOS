"""Куда уходят инструкции гостя в сессии X: по процессам, файлам и функциям (сборка v86 с kprof-sampler).

python3 tests/uprof.py --v86 build/v86-kprof [--sym ФАЙЛ=ФАЙЛ_С_СИМВОЛАМИ ...] [--calls ФАЙЛ] [--json build/uprof.json]

X запускается и остаётся (xinitrc: twm, xeyes, xcalc и ожидание), нагрузка - отдельные клиенты: xterm с
прокруткой и перерисовкой, как в tests/bench/xinitrc. После каждой пачки из 100003 инструкций сэмплер
пишет EIP и CR3; адресное пространство Xorg узнаётся по его /proc/PID/maps (CR3, у которого больше всего
выборок в отображениях Xorg). Счёт - в инструкциях, не во времени: JIT включён, как обычно.

--calls ФАЙЛ (например Xorg): вторым проходом с выключенным JIT считать вызовы внутри этого файла в
процессе Xorg - пары (адрес возврата, цель) для раскладки функций по страницам (tests/kprof.py --user).
"""
import argparse
import bisect
import collections
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
import bundle  # noqa: E402

XINITRC = """#!/bin/sh
twm -f /etc/X11/twmrc &
xeyes -geometry 180x135+560+40 &
xcalc -geometry +520+200 &
exec sleep 1000000
"""
LOAD = ("DISPLAY=:0 xterm -geometry 80x24+20+100 -e sh -c 'seq 1 6000; ls -lR /usr /etc; i=0; "
        "while [ $i -lt 40 ]; do clear; ls -l /usr/bin; i=$((i+1)); done'")
ALL_ON = "(emulator.v86.cpu.wm.exports.kprof_all_set(1), 1)"
ALL_OFF = """(() => { const c = emulator.v86.cpu, e = c.wm.exports, n = e.kprof_all_len();
  const b = Array.from(new Uint32Array(c.wasm_memory.buffer, e.kprof_all_ptr(), n)); e.kprof_all_set(0); return b; })()"""
JIT_OFF = "(() => { const e = emulator.v86.cpu.wm.exports; e.set_jit_config(5, 0xFFFFFFFF); e.jit_clear_cache_js(); return 1; })()"
CALLS_ON = "(() => { const e = emulator.v86.cpu.wm.exports; e.kprof_user(%d, %d, %d); e.kprof_calls_set(1); return 1; })()"
CALLS_OFF = """(() => { const c = emulator.v86.cpu, e = c.wm.exports;
  const t = new Uint32Array(c.wasm_memory.buffer, e.kprof_calls_ptr(), 3 * e.kprof_calls_size()), out = [];
  for (let i = 0; i < t.length; i += 3) if (t[i]) out.push([t[i], t[i + 1], t[i + 2]]);
  e.kprof_calls_set(0); e.kprof_user(0, 0, 0); return out; })()"""


def parse_maps(text):
    out = []
    for line in text.splitlines():
        f = line.split()
        if len(f) >= 6 and "x" in f[1]:
            lo, hi = (int(x, 16) for x in f[0].split("-"))
            out.append((lo, hi, int(f[2], 16), f[5]))
    return out


def xorg_cr3(samples, xm):
    """адресное пространство Xorg: PIE-программы без случайных адресов грузятся почти туда же, и xterm
    попадает в диапазон текста Xorg - считаются только библиотеки сервера (не сам Xorg, не libc и ld)"""
    own = [(lo, hi) for lo, hi, _, f in xm
           if not any(x in os.path.basename(f) for x in ("Xorg", "ld-musl", "libc.", "[vdso]", "libz."))]
    per = collections.Counter(s & ~0xFFF for e, s in samples if s & 3 == 3 and any(lo <= e < hi for lo, hi in own))
    return per.most_common(1)[0][0] if per else None


def symbols(path):
    out = subprocess.run(["nm", "-n", "--defined-only", path], capture_output=True, text=True).stdout
    if not out.strip():
        out = subprocess.run(["nm", "-D", "-n", "--defined-only", path], capture_output=True, text=True).stdout
    syms = []
    for line in out.splitlines():
        f = line.split()
        if len(f) == 3 and f[1] in "tTwW":
            syms.append((int(f[0], 16), f[2]))
    return syms


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n", 1)[1])
    ap.add_argument("--v86", required=True)
    ap.add_argument("--kernel")
    ap.add_argument("--bundle-py", default=os.path.join(ROOT, "bundle.py"))
    ap.add_argument("--sym", action="append", default=[], help="ИМЯ_ФАЙЛА=файл с символами (до strip)")
    ap.add_argument("--calls", help="файл в процессе Xorg, вызовы внутри которого считать (второй проход)")
    ap.add_argument("--file", action="append", default=[], help="ещё --file для bundle.py (свой Xorg)")
    ap.add_argument("--prep", action="append", default=[], help="ещё --prep для bundle.py")
    ap.add_argument("--json", default=os.path.join(ROOT, "build/uprof.json"))
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--load", help="своя нагрузка - команда в машине (DISPLAY=:0 уже задан)")
    a = ap.parse_args()
    load = "export DISPLAY=:0; " + a.load if a.load else LOAD
    tmp = tempfile.mkdtemp(prefix="kt-uprof-", dir=os.path.join(ROOT, "build"))
    page, xi = os.path.join(tmp, "u.html"), os.path.join(tmp, "xinitrc")
    open(xi, "w").write(XINITRC)
    os.chmod(xi, 0o755)
    cmd = [sys.executable, a.bundle_py, "-o", page, "-n", "uprof", "--cfg", "boot.mem=256", "--vga", "8", "--no-3d",
           "--v86", os.path.abspath(a.v86), "--file", xi + ":/root/.xinitrc"]
    for f in a.file:
        cmd += ["--file", f]
    for f in a.prep:
        cmd += ["--prep", f]
    if a.kernel:
        cmd += ["--kernel", os.path.abspath(a.kernel)]
    r = subprocess.run(cmd + ["xorg", "xeyes", "xcalc"], cwd=os.path.dirname(a.bundle_py), capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    c = bundle.Chrome(tempfile.mkdtemp(dir=tmp))
    data = {}
    try:
        c.open("file://" + page)
        t0 = time.time()
        while not c.eval("typeof agentReady !== 'undefined' && agentReady"):
            if time.time() - t0 > 240:
                raise RuntimeError("машина не загрузилась")
            time.sleep(0.05)
        c.eval(bundle.SETTLE % (1000, 60000))
        c.eval("send('startx 800x600\\r')")
        c.eval("exec('for i in $(seq 120); do test -S /tmp/.X11-unix/X0 && break; sleep 1; done; sleep 3')")
        maps = c.eval("exec('cat /proc/$(pidof Xorg)/maps')")["out"]
        c.eval("exec(%s)" % json.dumps(load))  # прогрев
        c.eval(ALL_ON)
        t = time.time()
        c.eval("exec(%s)" % json.dumps(load))
        raw = c.eval(ALL_OFF)
        print("нагрузка %.1f с, выборок %d" % (time.time() - t, len(raw) // 2), flush=True)
        data = {"maps": maps, "samples": raw}
        if a.calls:
            xm = parse_maps(maps)
            samples = list(zip(raw[0::2], raw[1::2]))
            cr3 = xorg_cr3(samples, xm)
            seg = [(lo, hi) for lo, hi, _, f in xm if os.path.basename(f) == a.calls]
            lo, hi = min(s[0] for s in seg), max(s[1] for s in seg)
            c.eval(JIT_OFF)
            c.eval(CALLS_ON % (cr3, lo, hi))
            t = time.time()
            c.eval("exec(%s)" % json.dumps(load))
            calls = c.eval(CALLS_OFF)
            print("вызовы в %s (%x-%x, cr3 %x): %.1f с, пар %d, вызовов %d" % (
                a.calls, lo, hi, cr3, time.time() - t, len(calls), sum(x[2] for x in calls)), flush=True)
            data["calls"] = {"file": a.calls, "lo": lo, "hi": hi, "cr3": cr3, "pairs": calls}
    finally:
        c.close()
        shutil.rmtree(tmp, ignore_errors=True)
    json.dump(data, open(a.json, "w"))
    report(data, a)


def report(data, a):
    xm = parse_maps(data["maps"])
    samples = list(zip(data["samples"][0::2], data["samples"][1::2]))
    n = len(samples)

    def in_x(e):
        for lo, hi, off, f in xm:
            if lo <= e < hi:
                return os.path.basename(f), e - lo + off
        return None
    xcr3 = xorg_cr3(samples, xm)
    by = collections.Counter()
    xfile = collections.Counter()
    syms = {k: symbols(v) for k, v in (s.split("=", 1) for s in a.sym)}
    by_sym = collections.Counter()
    for e, s in samples:
        kern = e >= 0xC0000000
        mine = (s & ~0xFFF) == xcr3
        by[("ядро" if kern else "программа") + (" (Xorg)" if mine else " (другие)")] += 1
        if mine and not kern:
            w = in_x(e)
            f = w[0] if w else "?"
            xfile[f] += 1
            if w and f in syms and syms[f]:
                ss = syms[f]
                addr = e if ss[0][0] >= 0x8000000 else w[1]
                i = bisect.bisect_right(ss, (addr, "\xff")) - 1
                by_sym[f + ": " + (ss[i][1] if i >= 0 else "?")] += 1
    print("\nвыборок %d (по 100003 инструкции)" % n)
    for k, v in by.most_common():
        print("  %5.1f%%  %s" % (100 * v / n, k))
    print("\nпроцесс Xorg по файлам, %% всех выборок (cr3 %s)" % (hex(xcr3) if xcr3 else "?"))
    for k, v in xfile.most_common(a.top):
        print("  %5.1f%%  %s" % (100 * v / n, k))
    if by_sym:
        print("\nпо функциям")
        for k, v in by_sym.most_common(a.top):
            print("  %5.1f%%  %s" % (100 * v / n, k))


if __name__ == "__main__":
    main()
