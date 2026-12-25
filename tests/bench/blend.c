#include <stdio.h>
#include <stdint.h>
#include <emmintrin.h>
#include <time.h>
// Смешивание двух изображений RGBA по четыре пикселя сразу. Проверяем каждый байт.
enum { N = 512 * 512 };
static uint8_t a[N * 4] __attribute__((aligned(16))), b[N * 4] __attribute__((aligned(16))),
    o[N * 4] __attribute__((aligned(16)));
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1.e-9 * t.tv_nsec;
}

static inline __m128i half(__m128i x, __m128i y, __m128i alpha, __m128i beta) {
    return _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(x, alpha), _mm_mullo_epi16(y, beta)), 8);
}

static __attribute__((noinline)) void blend(int k) {
    __m128i alpha = _mm_set1_epi16(k), beta = _mm_set1_epi16(256 - k), z = _mm_setzero_si128();
    for (int i = 0; i < N * 4; i += 16) {
        __m128i x = _mm_load_si128((const __m128i *)(a + i)), y = _mm_load_si128((const __m128i *)(b + i));
        __m128i l = half(_mm_unpacklo_epi8(x, z), _mm_unpacklo_epi8(y, z), alpha, beta);
        __m128i h = half(_mm_unpackhi_epi8(x, z), _mm_unpackhi_epi8(y, z), alpha, beta);
        _mm_store_si128((__m128i *)(o + i), _mm_packus_epi16(l, h));
    }
}

int main(void) {
    for (unsigned i = 0; i < N * 4; i++) {
        a[i] = i * 23 + (i >> 10);
        b[i] = i * 97 + (i >> 8);
    }
    for (int t = 0; t < 4; t++) {
        double start = now();
        for (int k = 0; k < 120; k++)
            blend(k + t);
        double dt = now() - start;
        unsigned s = 0;
        int k = 119 + t;
        for (int i = 0; i < 4 * N; i++) {
            if (o[i] != ((a[i] * k + b[i] * (256 - k)) >> 8)) return 1;
            s += o[i];
        }
        if (t) printf("TIME alpha %d %.6f %u\n", t, dt, s);
    }
    return 0;
}
