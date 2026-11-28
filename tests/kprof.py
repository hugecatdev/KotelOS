"""Профиль ядра и раскладка горячих функций по страницам (config/kernel-hot.txt).

python3 tests/kprof.py --v86 build/v86-kprof --kernel bzImage --map System.map
python3 tests/kprof.py --from build/kprof.json --map System.map    - только пересчитать раскладку

--kernel и --map - ядро, на котором снимать профиль (любое: адреса переводятся в имена по его System.map).
Раскладка считается по дереву сборки ядра (--tree, по умолчанию .cache/linux-6.6.32, собранное с патчем
03-v86-hot-text): из его vmlinux - точные размеры функций, из vmlinux.a и lib.a - какие секции идут из
объектов целиком. После новой раскладки - scripts/build-kernel.sh.

JIT v86 компилирует код постранично: вызов или возврат на другую 4К-страницу - выход из
скомпилированного кода в главный цикл, внутри страницы - переход в том же модуле. Функции ядра, которые
часто зовут друг друга, кладутся в одну страницу (scripts/build-kernel.sh, patches/linux/03-v86-hot-text.patch).

Нужна сборка v86 с patches/v86-experiments/kprof-sampler.patch:
  V86_DIR=build/v86-src OUT=build/v86-kprof EXTRA_PATCHES=patches/v86-experiments/kprof-sampler.patch \\
    scripts/build-v86.sh
В машине JIT выключается (все инструкции - через интерпретатор), и на нагрузках считаются:
- тепло: EIP после каждой пачки из 100003 инструкций (доля инструкций ядра по функциям);
- вызовы: каждый call в ядре - пара (адрес возврата, цель), т.е. сколько раз функция A звала B.
Нагрузки - четыре группы с равным весом: tests/kb.c (системные вызовы, ошибки страниц, fork, pipe,
переключение процессов), команды оболочки и запуск python, импорт tkinter и IDLE, сессия X (tests/bench/xinitrc).

Раскладка - как C3 (hfsort): по убыванию тепла каждая функция идёт в кластер своего самого частого
вызывающего, пока кластер не больше страницы; кластеры по убыванию плотности кладутся в страницы - в ту,
с которой у них больше всего вызовов, иначе в первую, где есть место. В файле страницы разделены строкой «-».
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

CC = os.path.join(ROOT, ".cache/i686-linux-musl-cross/bin/i686-linux-musl-gcc")
PAGE = 4096
CAP = PAGE - 64  # запас: выравнивание секций и последние 15 байт страницы (их JIT не компилирует)

JIT_OFF = "(() => { const e = emulator.v86.cpu.wm.exports; e.set_jit_config(5, 0xFFFFFFFF); e.jit_clear_cache_js(); return 1; })()"
ON = "(() => { const e = emulator.v86.cpu.wm.exports; e.kprof_set(1, %d, %d); e.kprof_calls_set(1); return 1; })()"
# выборки: запись [n, eip, ...] или 0 вне ядра; вызовы: тройки (адрес возврата, цель, сколько)
OFF = """(() => { const c = emulator.v86.cpu, e = c.wm.exports, n = e.kprof_len(), M = c.wasm_memory.buffer;
  const b = new Uint32Array(M, e.kprof_ptr(), n), heat = {};
  let all = 0, k = 0;
  for (let i = 0; i < n; ) { const m = b[i]; all++; if (m) { k++; heat[b[i + 1]] = (heat[b[i + 1]] || 0) + 1; } i += m + 1; }
  const t = new Uint32Array(M, e.kprof_calls_ptr(), 3 * e.kprof_calls_size()), calls = [];
  for (let i = 0; i < t.length; i += 3) if (t[i]) calls.push([t[i], t[i + 1], t[i + 2]]);
  e.kprof_set(0, 0, 0); e.kprof_calls_set(0);
  return { all, k, heat, calls }; })()"""

PY = "python3.12 -c 'import tkinter, tkinter.ttk, idlelib.pyshell'"
GROUPS = [
    ("kb", ["kb"]),
    ("shell", ["i=0; while [ $i -lt 100 ]; do /bin/true; i=$((i+1)); done",
               "seq 1 30000 | gzip -6 | wc -c", "ls -lR /usr/lib > /dev/null", "find / -xdev -type f 2>/dev/null | wc -l",
               "python3.12 -c pass", "dd if=/dev/zero bs=64k count=4000 2>/dev/null | cat > /dev/null"]),
    ("python", [PY]),
    ("x", ["startx 800x600"]),
]
PKGS = ["python3", "python-tkinter", "python-idle", "xorg", "xeyes", "xcalc"]


def build_kb(out):
    subprocess.run([CC, "-O2", "-static", "-o", out, os.path.join(ROOT, "tests/kb.c")], check=True)
    return out


def read_map(path):
    """функции по адресам (первое имя по адресу - главное, остальные - псевдонимы) и все символы"""
    names, marks = {}, {}
    for line in open(path):
        a, t, n = line.split()[:3]
        a = int(a, 16)
        if t in "tTwW":
            names.setdefault(a, []).append(n)
        marks[n] = a
    return sorted((a, v[0]) for a, v in names.items()), marks, names


def collect(a):
    _, marks, _ = read_map(a.map)
    tmp = tempfile.mkdtemp(prefix="kt-kprof-", dir=os.path.join(ROOT, "build"))
    page = os.path.join(tmp, "kp.html")
    kb = build_kb(os.path.join(tmp, "kb"))
    cmd = [sys.executable, a.bundle_py, "-o", page, "-n", "kprof", "--cfg", "boot.mem=256", "--vga", "8", "--no-3d",
           "--v86", os.path.abspath(a.v86), "--file", kb + ":/usr/bin/kb",
           "--file", os.path.join(ROOT, "tests/bench/xinitrc") + ":/root/.xinitrc"]
    if a.kernel:
        cmd += ["--kernel", os.path.abspath(a.kernel)]
    r = subprocess.run(cmd + PKGS, cwd=os.path.dirname(a.bundle_py), capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    c = bundle.Chrome(tempfile.mkdtemp(dir=tmp))
    out = {"groups": {}}
    try:
        c.open("file://" + page)
        t0 = time.time()
        while not c.eval("typeof agentReady !== 'undefined' && agentReady"):
            if time.time() - t0 > 240:
                raise RuntimeError("машина не загрузилась")
            time.sleep(0.05)
        c.eval(bundle.SETTLE % (1000, 60000))
        if not c.eval("typeof emulator.v86.cpu.wm.exports.kprof_calls_set === 'function'"):
            sys.exit("v86 без kprof-sampler.patch - см. --help")
        c.eval(JIT_OFF)
        for name, cmds in GROUPS:
            c.eval(ON % (marks["_stext"], marks["_etext"]))
            t = time.time()
            for x in cmds:
                r = c.eval("exec(%s)" % json.dumps(x))
                if r["code"]:
                    print("  %s: код %s %s" % (x[:40], r["code"], r["err"][-200:]), flush=True)
            g = c.eval(OFF)
            print("%-7s %5.1f с, выборок %d, в ядре %d (%.0f%%), пар вызовов %d, вызовов %d" % (
                name, time.time() - t, g["all"], g["k"], 100 * g["k"] / max(1, g["all"]), len(g["calls"]),
                sum(x[2] for x in g["calls"])), flush=True)
            out["groups"][name] = {"heat": g["heat"], "calls": g["calls"]}
    finally:
        c.close()
        shutil.rmtree(tmp, ignore_errors=True)
    return out


def nm_sizes(vmlinux):
    """размер по имени из ELF: все функции с этим именем (статические в разных файлах - одно правило
    *(.text.имя) заберёт их все), каждая с выравниванием секции 16 байт; псевдоним считается один раз"""
    out = subprocess.run(["nm", "-S", vmlinux], capture_output=True, text=True, check=True).stdout
    seen, size = set(), collections.Counter()
    for line in out.splitlines():
        f = line.split()
        if len(f) == 4 and f[2] in "tT" and (f[0], f[3]) not in seen:
            seen.add((f[0], f[3]))
            size[f[3]] += (int(f[1], 16) + 15) // 16 * 16
    return size


# секции, которые идут целиком из объекта (не по функциям): asm .text, вход, noinstr. sched и cpuidle
# не двигаются - их границы читает ядро (wchan, простой процессора)
WHOLE = (".text", ".entry.text", ".noinstr.text", ".spinlock.text")
FIXED = (".sched.text", ".cpuidle.text")


def whole(sec):
    """секция идёт из объекта целиком (вход в ядро разбит на .entry.text.* - patches/linux/05)"""
    return sec in WHOLE or sec.startswith(".entry.text.")


def objtab(tree):
    """по объектам vmlinux.a и библиотек ядра (lib.a): имя символа -> (объект, секция), размеры секций
    (с выравниванием)"""
    members = []
    for ar in ("vmlinux.a", "arch/x86/lib/lib.a", "lib/lib.a"):
        members += subprocess.run(["ar", "t", ar], cwd=tree, capture_output=True, text=True, check=True).stdout.split()
    where, secsize = {}, {}
    for m in members:
        h = subprocess.run(["objdump", "-h", "-t", m], cwd=tree, capture_output=True, text=True).stdout
        for line in h.splitlines():
            f = line.split()
            if len(f) == 7 and f[0].isdigit() and (whole(f[1]) or f[1] in FIXED):
                al = 1 << int(f[6].split("**")[1])
                secsize[m + ":" + f[1]] = (int(f[2], 16) + al - 1) // al * al
            elif len(f) >= 5 and (whole(f[-3]) or f[-3] in FIXED) and f[-1] not in where:
                where[f[-1]] = (m, f[-3])
    return where, secsize


def layout(data, mapfile, vmlinux=None, tree=None):
    syms, marks, aliases = read_map(mapfile)
    addrs = [s[0] for s in syms]
    size = {n: syms[i + 1][0] - ad for i, (ad, n) in enumerate(syms[:-1])}
    if vmlinux:
        size.update(nm_sizes(vmlinux))
    addr = {n: ad for ad, n in syms}
    # функция - узел сама (её секция .text.имя); код из секций, которые идут из объекта целиком
    # (asm, вход в ядро, noinstr), - узел «объект:секция»; sched и cpuidle - «@», не двигаются
    where, secsize = objtab(tree) if tree else ({}, {})
    size.update(secsize)
    lo_init, hi_init = marks.get("_sinittext", 0), marks.get("_einittext", 0)
    if not tree:
        fixed = [(marks[s], marks[e]) for s, e in (("__entry_text_start", "__entry_text_end"),
                                                   ("__noinstr_text_start", "__noinstr_text_end"),
                                                   ("__sched_text_start", "__sched_text_end"))]

    def node(a):
        if lo_init <= a < hi_init or not (marks["_stext"] <= a < marks["_etext"]):
            return None
        i = bisect.bisect_right(addrs, a) - 1
        n = syms[i][1] if i >= 0 else None
        if not tree:
            return "@" if any(s <= a < e for s, e in fixed) else n
        if n in where:
            m, sec = where[n]
            return "@" if sec in FIXED else m + ":" + sec
        return n

    heat, calls = collections.Counter(), collections.Counter()
    for g in data["groups"].values():  # группы с равным весом
        hw = 1.0 / max(1, sum(g["heat"].values()))
        for a, k in g["heat"].items():
            n = node(int(a))
            if n:
                heat[n] += k * hw
        cw = 1.0 / max(1, sum(x[2] for x in g["calls"]))
        for ret, to, k in g["calls"]:
            p, q = node(ret), node(to)
            if p and q and p != q:
                calls[p, q] += k * cw
    total = sum(calls.values())
    fx = sum(w for (p, q), w in calls.items() if p == "@" or q == "@")
    print("вызовов с участием входа/noinstr/sched: %.0f%%" % (100 * fx / total))
    funcs = {n for pq in calls for n in pq} | set(heat)
    funcs.discard("@")
    callers = collections.defaultdict(list)
    for (p, q), w in calls.items():
        callers[q].append((w, p))
    # C3: по убыванию тепла (с вызовами) - в кластер самого частого вызывающего
    score = collections.Counter(heat)
    for (p, q), w in calls.items():
        score[p] += w
        score[q] += w
    cl = {n: [n] for n in funcs}
    where = {n: n for n in funcs}
    csize = {n: size.get(n, 64) for n in funcs}
    for f in sorted(funcs, key=lambda n: -score[n]):
        best = max((x for x in callers[f] if x[1] != "@"), default=None)
        if not best:
            continue
        a, b = where[best[1]], where[f]
        if a == b or csize[a] + csize[b] > CAP:
            continue
        cl[a] += cl.pop(b)
        csize[a] += csize.pop(b)
        for x in cl[a]:
            where[x] = a
    # кластеры по страницам: самые плотные первыми; в страницу, с которой больше всего вызовов
    link = collections.Counter()
    for (p, q), w in calls.items():
        if p != "@" and q != "@" and where[p] != where[q]:
            link[where[p], where[q]] += w
            link[where[q], where[p]] += w
    order = sorted(cl, key=lambda k: -sum(score[x] for x in cl[k]) / max(1, csize[k]))
    pages, free, on = [], [], {}
    for k in order:
        if sum(score[x] for x in cl[k]) == 0:
            continue
        fit = [i for i in range(len(pages)) if free[i] >= csize[k]]
        if fit:
            i = max(fit, key=lambda i: (sum(link[k, o] for o in pages[i]), -i))
        else:
            pages.append([])
            free.append(CAP if csize[k] <= CAP else -(-csize[k] // PAGE) * PAGE - 64)
            i = len(pages) - 1
        pages[i].append(k)
        free[i] -= csize[k]
        on[k] = i
    cross = sum(w for (p, q), w in calls.items() if p != "@" and q != "@" and on.get(where[p]) != on.get(where[q]))
    inner = total - fx
    print("функций %d, страниц %d (%.0f КБ кода); вызовы между функциями вне особых секций: в одной странице %.0f%%, между страницами %.0f%%" % (
        sum(len(cl[k]) for p in pages for k in p), len(pages), sum(csize[k] for p in pages for k in p) / 1024,
        100 * (inner - cross) / max(1e-9, inner), 100 * cross / max(1e-9, inner)))
    out = []
    for p in pages:
        out.append("-")
        out += [x for k in p for f in cl[k] for x in ([f] if ":" in f else aliases[addr[f]])]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n", 1)[1])
    ap.add_argument("--v86", help="сборка v86 с kprof-sampler.patch")
    ap.add_argument("--kernel", help="ядро (по умолчанию - бандла)")
    ap.add_argument("--map", default=os.path.join(ROOT, ".cache/linux-6.6.32/System.map"))
    ap.add_argument("--bundle-py", default=os.path.join(ROOT, "bundle.py"), help="bundle.py, которым собрать машину")
    ap.add_argument("--sizes", metavar="VMLINUX", help="размеры функций из vmlinux сборки с -ffunction-sections "
                    "(по умолчанию - vmlinux из --tree)")
    ap.add_argument("--tree", default=os.path.join(ROOT, ".cache/linux-6.6.32"),
                    help="дерево сборки ядра с патчем 03: вход в ядро, noinstr и asm - по объектам из его архивов")
    ap.add_argument("--from", dest="src", help="выборки из файла --json, без машины")
    ap.add_argument("--json", default=os.path.join(ROOT, "build/kprof.json"))
    ap.add_argument("--out", default=os.path.join(ROOT, "config/kernel-hot.txt"))
    a = ap.parse_args()
    if a.src:
        data = json.load(open(a.src))
    else:
        if not a.v86:
            sys.exit("нужна --v86 (сборка с kprof-sampler.patch), см. --help")
        data = collect(a)
        json.dump(data, open(a.json, "w"))
    if not os.path.exists(os.path.join(a.tree, "vmlinux.a")):
        sys.exit("нет собранного ядра в %s (--tree): сначала scripts/build-kernel.sh" % a.tree)
    lines = layout(data, a.map, a.sizes or os.path.join(a.tree, "vmlinux"), a.tree)
    with open(a.out, "w") as f:
        f.write("# горячий код ядра по страницам (tests/kprof.py): «-» - начало страницы, «объект:секция» - секция\n"
                "# объекта (вход в ядро, noinstr, asm), остальное - функции. scripts/build-kernel.sh кладёт их\n"
                "# в начало текста ядра (patches/linux/03-v86-hot-text.patch)\n")
        f.write("".join(n + "\n" for n in lines))
    print("->", os.path.relpath(a.out, ROOT))


if __name__ == "__main__":
    main()
