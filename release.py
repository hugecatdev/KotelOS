#!/usr/bin/env python3
"""Собрать бандлы сайта по описаниям bundles/ИМЯ.txt в site/ИМЯ/index.html, рядом - файлы приложения (--pwa).
Описание можно дать и путём (./release.py свой/путь/имя.txt) - свои сборки вне bundles/*.txt: scripts/pages.sh
их не выкладывает."""
import argparse
import glob
import os
import shlex
import subprocess
import sys

DEFS = "bundles"
SITE = "site"


def main():
    ap = argparse.ArgumentParser(description="собрать бандлы по описаниям %s/ИМЯ.txt в %s/ИМЯ/index.html" % (DEFS, SITE))
    ap.add_argument("bundles", nargs="*", help="какие бандлы собрать: ИМЯ или путь к описанию .txt (по умолчанию все из %s/)" % DEFS)
    ap.add_argument("--build", action="store_true", help="сначала пересобрать образ и пакеты: ./build.sh")
    a = ap.parse_args()
    paths = [os.path.abspath(n) for n in a.bundles if n.endswith(".txt") and os.path.isfile(n)]
    os.chdir(os.path.dirname(os.path.abspath(__file__)))
    sys.stdout.reconfigure(line_buffering=True)
    defs = {os.path.basename(p)[:-4]: p for p in sorted(glob.glob(DEFS + "/*.txt"))}
    for p in paths:
        defs[os.path.basename(p)[:-4]] = p
    names = [os.path.basename(n)[:-4] if n.endswith(".txt") else n for n in a.bundles] or list(defs)
    unknown = [n for n in names if n not in defs]
    if unknown:
        sys.exit("нет описания %s (есть: %s)" % (" ".join(unknown), " ".join(defs)))
    if a.build:
        subprocess.run(["./build.sh"], check=True)
    for name in names:
        args = shlex.split(open(defs[name]).read(), comments=True)
        # бандл лежит в ИМЯ/, репозиторий - рядом: относительный адрес годится и для корня сайта, и
        # для github.io/<репозиторий>/, где /repo указал бы мимо
        if not any(x.startswith("pkg.repo=") for x in args):
            args += ["--cfg", "pkg.repo=../repo"]
        # сборки сайта ставятся приложением и открываются без сети: рядом с index.html - manifest, sw.js, значок
        if "--pwa" not in args:
            args.append("--pwa")
        out = os.path.join(SITE, name, "index.html")
        tmp = out + ".tmp"
        # сайт может раздаваться прямо сейчас: старый бандл заменяется только готовым новым
        if os.path.exists(tmp):
            os.remove(tmp)
        r = subprocess.run([sys.executable, "-B", "bundle.py"] + args + ["-n", name, "-o", tmp])
        if r.returncode:
            sys.exit("%s не собрался, в %s осталось как было" % (name, out))
        os.replace(tmp, out)
        print("  выложен в %s" % out)


if __name__ == "__main__":
    main()
