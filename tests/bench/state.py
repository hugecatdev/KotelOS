#!/usr/bin/env python3
"""Измерить сохранение и восстановление v86 на готовых HTML со снимком zstd.

python3 tests/bench/state.py -n 7 build/old/python/index.html site/python/index.html

Каждому файлу выделяется свой Chromium. Машины останавливаются после загрузки.
Сравниваем работу движка в памяти, без gzip, IndexedDB, скачивания и запуска ОС.
"""

import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from statistics import median
import sys
import tempfile
import threading

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT), str(ROOT / "tests")]
import bench  # noqa: E402
import bundle  # noqa: E402
from run import Suite  # noqa: E402
from shots import serve  # noqa: E402

STEPS = {
    "save": "window.rawImage = await emulator.save_state()",
    "restore": "await emulator.restore_state(window.rawImage)",
    "zstd": "await emulator.restore_state(window.compressedImage)",
}


def prepare(page, directory):
    directory.mkdir()
    (directory / "index.html").symlink_to(page.resolve())
    for name in ("sw.js", "manifest.webmanifest", "icon.png"):
        file = page.with_name(name)
        if file.is_file():
            (directory / name).symlink_to(file.resolve())
    data = page.read_bytes()
    marker = b'<script type="application/base64" id="kt-state">'
    start = data.index(marker) + len(marker)
    compressed = base64.b64decode(
        data[start : data.index(b"</script>", start)], validate=True
    )
    if not compressed.startswith(b"\x28\xb5\x2f\xfd"):
        raise ValueError(f"{page} не содержит снимка zstd")
    (directory / "state.zst").write_bytes(compressed)


def measure(tmp, url, barrier, rounds):
    suite = Suite(tmp, url)
    times = {key: [] for key in STEPS}
    try:
        # Каждый Chrome получает отдельный профиль. Не наследуем каналы соседнего процесса.
        with bench.CHROME_LOCK:
            suite.c = bundle.Chrome(tempfile.mkdtemp(dir=tmp))
        suite.c.open(url)
        suite.wait_ready(timeout=180)
        suite.ev(bundle.SETTLE % (1000, 60000))
        suite.ev("emulator.stop()")
        suite.ev(
            "fetch('state.zst').then(r => r.arrayBuffer()).then(b => { window.packedImage = b; })"
        )
        for i in range(rounds + 1):
            suite.ev("window.rawImage = null")
            for key, command in STEPS.items():
                if key == "zstd":
                    # Воркер забирает переданный буфер. Подготовка копии не входит в замер.
                    suite.ev(
                        "window.compressedImage = emulator.worker ? window.packedImage.slice(0) : window.packedImage; void 0"
                    )
                suite.c.call("HeapProfiler.collectGarbage")
                barrier.wait()
                elapsed = suite.ev(
                    "(async () => { const t = performance.now(); "
                    + command
                    + "; return performance.now() - t; })()"
                )
                if i:
                    times[key].append(elapsed)
        return times
    except Exception:
        barrier.abort()
        raise
    finally:
        if suite.c:
            suite.c.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pages", type=Path, nargs="+")
    parser.add_argument("-n", type=int, default=7, help="число замеров после прогрева")
    args = parser.parse_args()
    if args.n < 1:
        parser.error("нужен хотя бы один замер")
    count = len(args.pages)
    with tempfile.TemporaryDirectory(prefix="kt-state-") as tmp:
        www = Path(tmp) / "www"
        www.mkdir()
        for i, page in enumerate(args.pages):
            prepare(page, www / str(i))
        server = serve(str(www))
        barrier = threading.Barrier(count, timeout=240)
        try:
            with ThreadPoolExecutor(max_workers=count) as pool:
                urls = [
                    f"http://127.0.0.1:{server.server_port}/{i}/" for i in range(count)
                ]
                jobs = [pool.submit(measure, tmp, u, barrier, args.n) for u in urls]
                results = [job.result() for job in jobs]
        finally:
            server.shutdown()
            server.server_close()
    for page, data in zip(args.pages, results):
        print(page)
        for key, values in data.items():
            factor = median(a / b for a, b in zip(results[0][key], values))
            print(f"  {key:8} {median(values):7.1f} мс  {factor:5.2f}×")


if __name__ == "__main__":
    main()
