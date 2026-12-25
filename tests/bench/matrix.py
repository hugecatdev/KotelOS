"""Два произведения матриц. Время операций в гостевой Linux, после прогрева."""

import time
import zlib
import numpy as np

for dtype in (np.float32, np.float64):
    size = 448
    a = (np.arange(size * size).reshape(size, size) % 7 - 3).astype(dtype)
    b = (np.arange(size * size).reshape(size, size) % 11 - 4).astype(dtype)
    ref = a @ b
    for sample in range(3):
        t = time.perf_counter()
        for _ in range(2):
            c = a @ b
        elapsed = time.perf_counter() - t
        crc = zlib.crc32(c)
        assert np.array_equal(c, ref) and crc == (
            998618725 if dtype == np.float32 else 3059199387
        )
        print(
            dtype.__name__,
            "2 x 448x448",
            round(elapsed, 3),
            "s",
            "CRC32",
            crc,
            flush=True,
        )
