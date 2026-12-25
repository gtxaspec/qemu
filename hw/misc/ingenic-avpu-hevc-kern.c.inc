/*
 * Ingenic AVPU H.265 encoder: transforms, quantizer and block measures
 *
 * Included twice by ingenic-avpu-hevc.c, as HK(name) for the host's baseline
 * (eight lanes of 16 bits: SSE2, NEON, or what the compiler makes of it) and
 * for AVX2 (sixteen). Every sum and rounding is 8.6.4.2's and the HM
 * encoder's, bit for bit: a block of samples' residuals and its coefficients
 * fit 16 bits, the products' sums 32.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifdef HK_AVX2
#define HK_LANES 16
#else
#define HK_LANES 8
#endif

typedef int16_t HK(vh) __attribute__((vector_size(2 * HK_LANES)));
typedef int32_t HK(vs) __attribute__((vector_size(2 * HK_LANES)));

/*
 * Two vectors made ready to be multiplied by two factors, and the sums of
 * such products: of which lanes is up to the host, narrow() undoes it
 */
typedef struct HK(pair) {
    HK(vh) a, b;
} HK(pair);

typedef struct HK(sum) {
    HK(vs) a, b;
} HK(sum);

static inline HK_AI HK(vh) HK(load)(const int16_t *p)
{
    HK(vh) v;

    memcpy(&v, p, sizeof(v));
    return v;
}

static inline HK_AI void HK(store)(int16_t *p, HK(vh) v)
{
    memcpy(p, &v, sizeof(v));
}

/* HK_LANES bytes, as 16 bits each */
static inline HK_AI HK(vh) HK(bytes)(const uint8_t *p)
{
#ifdef HK_AVX2
    return (HK(vh))_mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)p));
#else
    return hevc_load8(p);
#endif
}

#if defined(HK_AVX2)
static inline HK_AI HK(pair) HK(zip)(HK(vh) a, HK(vh) b)
{
    return (HK(pair)) {
        (HK(vh))_mm256_unpacklo_epi16((__m256i)a, (__m256i)b),
        (HK(vh))_mm256_unpackhi_epi16((__m256i)a, (__m256i)b),
    };
}

/* @s + the first of the pair x @f's low half + the second x its high half */
static inline HK_AI HK(sum) HK(mac)(HK(sum) s, HK(pair) p, int32_t f)
{
    __m256i c = _mm256_set1_epi32(f);

    s.a += (HK(vs))_mm256_madd_epi16((__m256i)p.a, c);
    s.b += (HK(vs))_mm256_madd_epi16((__m256i)p.b, c);
    return s;
}

/* The sums in 16 bits, saturated */
static inline HK_AI HK(vh) HK(narrow)(HK(sum) s)
{
    return (HK(vh))_mm256_packs_epi32((__m256i)s.a, (__m256i)s.b);
}

/* The products of lanes, all unsigned */
static inline HK_AI HK(sum) HK(mulu)(HK(vh) a, HK(vh) b)
{
    __m256i lo = _mm256_mullo_epi16((__m256i)a, (__m256i)b);
    __m256i hi = _mm256_mulhi_epu16((__m256i)a, (__m256i)b);

    return (HK(sum)) { (HK(vs))_mm256_unpacklo_epi16(lo, hi),
                       (HK(vs))_mm256_unpackhi_epi16(lo, hi) };
}

static inline HK_AI void HK(store32)(int32_t *p, HK(sum) s)
{
    __m256i a = (__m256i)s.a, b = (__m256i)s.b;

    _mm256_storeu_si256((__m256i *)p, _mm256_permute2x128_si256(a, b, 0x20));
    _mm256_storeu_si256((__m256i *)(p + 8),
                        _mm256_permute2x128_si256(a, b, 0x31));
}

static inline HK_AI HK(vh) HK(abs)(HK(vh) a)
{
    return (HK(vh))_mm256_abs_epi16((__m256i)a);
}

static inline HK_AI HK(vh) HK(max)(HK(vh) a, HK(vh) b)
{
    return (HK(vh))_mm256_max_epi16((__m256i)a, (__m256i)b);
}

static inline HK_AI bool HK(zero)(HK(vh) a)
{
    return _mm256_testz_si256((__m256i)a, (__m256i)a);
}
#elif defined(CONFIG_AVX2_OPT)
static inline HK_AI HK(pair) HK(zip)(HK(vh) a, HK(vh) b)
{
    return (HK(pair)) { (HK(vh))_mm_unpacklo_epi16((__m128i)a, (__m128i)b),
                        (HK(vh))_mm_unpackhi_epi16((__m128i)a, (__m128i)b) };
}

static inline HK_AI HK(sum) HK(mac)(HK(sum) s, HK(pair) p, int32_t f)
{
    __m128i c = _mm_set1_epi32(f);

    s.a += (HK(vs))_mm_madd_epi16((__m128i)p.a, c);
    s.b += (HK(vs))_mm_madd_epi16((__m128i)p.b, c);
    return s;
}

static inline HK_AI HK(vh) HK(narrow)(HK(sum) s)
{
    return (HK(vh))_mm_packs_epi32((__m128i)s.a, (__m128i)s.b);
}

static inline HK_AI HK(sum) HK(mulu)(HK(vh) a, HK(vh) b)
{
    __m128i lo = _mm_mullo_epi16((__m128i)a, (__m128i)b);
    __m128i hi = _mm_mulhi_epu16((__m128i)a, (__m128i)b);

    return (HK(sum)) { (HK(vs))_mm_unpacklo_epi16(lo, hi),
                       (HK(vs))_mm_unpackhi_epi16(lo, hi) };
}

static inline HK_AI HK(vh) HK(abs)(HK(vh) a)
{
    return (HK(vh))_mm_max_epi16((__m128i)a, (__m128i)-a);
}

static inline HK_AI HK(vh) HK(max)(HK(vh) a, HK(vh) b)
{
    return (HK(vh))_mm_max_epi16((__m128i)a, (__m128i)b);
}
#elif defined(__ARM_NEON)
static inline HK_AI HK(pair) HK(zip)(HK(vh) a, HK(vh) b)
{
    return (HK(pair)) { a, b };
}

static inline HK_AI HK(sum) HK(mac)(HK(sum) s, HK(pair) p, int32_t f)
{
    int16x8_t a = (int16x8_t)p.a, b = (int16x8_t)p.b;
    int32x4_t lo = (int32x4_t)s.a, hi = (int32x4_t)s.b;
    int16_t fa = f, fb = f >> 16;

    lo = vmlal_n_s16(lo, vget_low_s16(a), fa);
    hi = vmlal_high_n_s16(hi, a, fa);
    lo = vmlal_n_s16(lo, vget_low_s16(b), fb);
    hi = vmlal_high_n_s16(hi, b, fb);
    return (HK(sum)) { (HK(vs))lo, (HK(vs))hi };
}

static inline HK_AI HK(vh) HK(narrow)(HK(sum) s)
{
    return (HK(vh))vqmovn_high_s32(vqmovn_s32((int32x4_t)s.a),
                                   (int32x4_t)s.b);
}

static inline HK_AI HK(sum) HK(mulu)(HK(vh) a, HK(vh) b)
{
    uint16x8_t x = (uint16x8_t)a, y = (uint16x8_t)b;

    return (HK(sum)) { (HK(vs))vmull_u16(vget_low_u16(x), vget_low_u16(y)),
                       (HK(vs))vmull_high_u16(x, y) };
}

static inline HK_AI HK(vh) HK(abs)(HK(vh) a)
{
    return (HK(vh))vabsq_s16((int16x8_t)a);
}

static inline HK_AI HK(vh) HK(max)(HK(vh) a, HK(vh) b)
{
    return (HK(vh))vmaxq_s16((int16x8_t)a, (int16x8_t)b);
}
#else
typedef int16_t HK(half) __attribute__((vector_size(8)));

static inline HK_AI HK(vs) HK(wide)(HK(vh) a, int hi)
{
    HK(half) h;

    memcpy(&h, (char *)&a + 8 * hi, 8);
    return __builtin_convertvector(h, HK(vs));
}

static inline HK_AI HK(pair) HK(zip)(HK(vh) a, HK(vh) b)
{
    return (HK(pair)) { a, b };
}

static inline HK_AI HK(sum) HK(mac)(HK(sum) s, HK(pair) p, int32_t f)
{
    int32_t fa = (int16_t)f, fb = f >> 16;

    s.a += HK(wide)(p.a, 0) * fa + HK(wide)(p.b, 0) * fb;
    s.b += HK(wide)(p.a, 1) * fa + HK(wide)(p.b, 1) * fb;
    return s;
}

static inline HK_AI HK(vh) HK(narrow)(HK(sum) s)
{
    int32_t v[8];
    int16_t o[8];

    memcpy(v, &s, sizeof(v));
    for (int i = 0; i < 8; i++) {
        o[i] = MIN(MAX(v[i], -32768), 32767);
    }
    return HK(load)(o);
}

static inline HK_AI HK(sum) HK(mulu)(HK(vh) a, HK(vh) b)
{
    return (HK(sum)) {
        (HK(wide)(a, 0) & 0xffff) * (HK(wide)(b, 0) & 0xffff),
        (HK(wide)(a, 1) & 0xffff) * (HK(wide)(b, 1) & 0xffff),
    };
}

static inline HK_AI HK(vh) HK(abs)(HK(vh) a)
{
    HK(vh) m = a >> 15;

    return (a ^ m) - m;
}

static inline HK_AI HK(vh) HK(max)(HK(vh) a, HK(vh) b)
{
    HK(vh) m = a > b;

    return (a & m) | (b & ~m);
}
#endif

#ifndef HK_AVX2
static inline HK_AI void HK(store32)(int32_t *p, HK(sum) s)
{
    memcpy(p, &s, sizeof(s));
}

static inline HK_AI bool HK(zero)(HK(vh) a)
{
    uint64_t w[2];

    memcpy(w, &a, sizeof(w));
    return !(w[0] | w[1]);
}
#endif

/* The sums rounded and shifted down, in 16 bits */
static inline HK_AI HK(vh) HK(down)(HK(sum) s, int shift)
{
    int32_t half = 1 << (shift - 1);

    s.a = (s.a + half) >> shift;
    s.b = (s.b + half) >> shift;
    return HK(narrow)(s);
}

/*
 * The n x n samples at @in, rows @n apart, transposed: the first @rows rows
 * of the result alone
 */
static inline HK_AI void HK(flip)(int n, int rows, const int16_t *in,
                                  int16_t *out)
{
    for (int y = 0; y < n; y += 8) {
        for (int x = 0; x < rows; x += 8) {
            hevc_v8h v[8], w[8];

            for (int i = 0; i < 8; i++) {
                memcpy(&v[i], in + (y + i) * n + x, 16);
            }
            for (int st = 0; st < 3; st++) {
                for (int i = 0; i < 4; i++) {
                    w[2 * i] = HEVC_SHUF2(v[i], v[i + 4], 0, 8, 1, 9, 2, 10,
                                          3, 11);
                    w[2 * i + 1] = HEVC_SHUF2(v[i], v[i + 4], 4, 12, 5, 13, 6,
                                              14, 7, 15);
                }
                memcpy(v, w, sizeof(v));
            }
            for (int i = 0; i < 8; i++) {
                memcpy(out + (x + i) * n + y, &v[i], 16);
            }
        }
    }
}

/*
 * The forward transform down HK_LANES columns of n samples, rows @st apart.
 * Basis k of the n points is k * 32 / n of the 32, symmetric for an even k
 * and antisymmetric for an odd one: the odd outputs are of the differences of
 * the halves, the even ones the transform of half the size of their sums. A
 * sum of all n samples must fit 16 bits for that; where it may not (@big)
 * the products take the samples as they are
 */
static inline HK_AI void HK(fwd)(int n, int st, const int16_t *in,
                                 int16_t *out, int shift, bool big)
{
    HK(vh) x[32];
    HK(pair) p[16];

    for (int i = 0; i < n; i++) {
        x[i] = HK(load)(in + i * st);
    }
    if (big) {
        for (int i = 0; i < n / 2; i++) {
            p[i] = HK(zip)(x[i], x[n - 1 - i]);
        }
        for (int k = 0; k < n; k++) {
            const int8_t *row = tables.dct[k * (32 / n)];
            HK(sum) s = { { 0 } };

            for (int i = 0; i < n / 2; i++) {
                int32_t c = row[i];

                s = HK(mac)(s, p[i], (c & 0xffff) | (k & 1 ? -c : c) * 65536);
            }
            HK(store)(out + k * st, HK(down)(s, shift));
        }
        return;
    }
    for (int m = n; m > 2; m /= 2) {
        int h = m / 2;

        for (int i = 0; i < h; i += 2) {
            p[i / 2] = HK(zip)(x[i] - x[m - 1 - i], x[i + 1] - x[m - 2 - i]);
        }
        for (int i = 0; i < h; i++) {
            x[i] += x[m - 1 - i];
        }
        for (int k = 1; k < m; k += 2) {
            const int32_t *c = tables.fwd[k * (32 / m)];
            HK(sum) s = { { 0 } };

            for (int i = 0; i < h / 2; i++) {
                s = HK(mac)(s, p[i], c[i]);
            }
            HK(store)(out + k * (n / m) * st, HK(down)(s, shift));
        }
    }
    p[0] = HK(zip)(x[0], x[1]);
    HK(store)(out, HK(down)(HK(mac)((HK(sum)) { { 0 } }, p[0],
                                    64 | 64 << 16), shift));
    HK(store)(out + n / 2 * st, HK(down)(HK(mac)((HK(sum)) { { 0 } }, p[0],
                                                 64 | -64 * 65536), shift));
}

/*
 * The inverse transform down HK_LANES columns, only the first @nk of the n
 * coefficients of each being there
 */
static inline HK_AI void HK(inv)(int n, int st, int nk, const int16_t *in,
                                 int16_t *out, int shift)
{
    int32_t half = 1 << (shift - 1);
    HK(sum) e[32], o;
    HK(vh) none = { 0 };
    HK(pair) p[8];

    p[0] = HK(zip)(HK(load)(in), nk > n / 2 ? HK(load)(in + n / 2 * st) : none);
    e[0] = HK(mac)((HK(sum)) { { 0 } }, p[0], 64 | 64 << 16);
    e[1] = HK(mac)((HK(sum)) { { 0 } }, p[0], 64 | -64 * 65536);
    for (int m = 4, lv = 0; m <= n; m *= 2, lv++) {
        int by = n / m, h = m / 2, np = 0;

        /* the odd coefficients of the m points, in twos */
        for (int k = 1; k < m && k * by < nk; k += 4) {
            p[np++] = HK(zip)(HK(load)(in + k * by * st),
                              (k + 2) * by < nk ?
                              HK(load)(in + (k + 2) * by * st) : none);
        }
        for (int i = h - 1; i >= 0; i--) {
            const int32_t *c = tables.inv[lv][i];
            HK(sum) v = e[i];

            o = (HK(sum)) { { 0 } };
            for (int k = 0; k < np; k++) {
                o = HK(mac)(o, p[k], c[k]);
            }
            e[m - 1 - i].a = v.a - o.a;
            e[m - 1 - i].b = v.b - o.b;
            e[i].a = v.a + o.a;
            e[i].b = v.b + o.b;
        }
    }
    for (int i = 0; i < n; i++) {
        e[i].a = (e[i].a + half) >> shift;
        e[i].b = (e[i].b + half) >> shift;
        HK(store)(out + i * st, HK(narrow)(e[i]));
    }
}

static inline HK_AI void HK(fdct_n)(int n, int log2, const int16_t *res,
                                    int16_t *coef)
{
    QEMU_UNINITIALIZED int16_t a[32 * 32], b[32 * 32];
    HK(vh) all = { 0 };
    uint16_t m[HK_LANES], top = 0;

    HK(flip)(n, n, res, a);
    for (int x = 0; x < n; x += HK_LANES) {
        HK(fwd)(n, n, a + x, b + x, log2 - 1, false);
    }
    for (int i = 0; i < n * n; i += HK_LANES) {
        HK(vh) v = HK(load)(b + i);

        all |= v ^ (v >> 15);
    }
    memcpy(m, &all, sizeof(m));
    for (int i = 0; i < HK_LANES; i++) {
        top |= m[i];
    }
    HK(flip)(n, n, b, a);
    for (int x = 0; x < n; x += HK_LANES) {
        if (top < 65536 / n - 1) {
            HK(fwd)(n, n, a + x, coef + x, log2 + 6, false);
        } else {
            HK(fwd)(n, n, a + x, coef + x, log2 + 6, true);
        }
    }
}

static inline HK_AI void HK(idct_n)(int n, const int16_t *d, int nx, int ny,
                                    int16_t *res)
{
    QEMU_UNINITIALIZED int16_t a[32 * 32], b[32 * 32];

    nx = MAX(nx, 1);
    for (int x = 0; x < nx; x += HK_LANES) {
        HK(inv)(n, n, ny, d + x, a + x, 7);
    }
    HK(flip)(n, nx, a, b);
    for (int x = 0; x < n; x += HK_LANES) {
        HK(inv)(n, n, nx, b + x, a + x, 12);
    }
    HK(flip)(n, n, a, res);
}

#ifndef HK_AVX2
/* 4x4, in the low half of the lanes */
static void hevc_flip4(const int16_t *in, int ist, int16_t *out, int ost)
{
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            out[x * ost + y] = in[y * ist + x];
        }
    }
}

static void hevc_fdct4(const int16_t *res, int16_t *coef)
{
    int16_t a[4 * 8] = { 0 }, b[4 * 8];

    hevc_flip4(res, 4, a, 8);
    HK(fwd)(4, 8, a, b, 1, false);
    hevc_flip4(b, 8, a, 8);
    HK(fwd)(4, 8, a, b, 8, true);
    for (int y = 0; y < 4; y++) {
        memcpy(coef + y * 4, b + y * 8, 8);
    }
}

static void hevc_idct4(const int16_t *d, int ny, int16_t *res)
{
    int16_t a[4 * 8] = { 0 }, b[4 * 8];

    for (int y = 0; y < ny; y++) {
        memcpy(a + y * 8, d + y * 4, 8);
    }
    HK(inv)(4, 8, ny, a, b, 7);
    hevc_flip4(b, 8, a, 8);
    HK(inv)(4, 8, 4, a, b, 12);
    hevc_flip4(b, 8, res, 4);
}
#endif

/*
 * The HM encoder's forward DCT of the n x n residual @res: along its rows,
 * then down the columns of that
 */
static HK_ATTR void HK(fdct)(const int16_t *res, int log2, int16_t *coef)
{
    switch (log2) {
    case 5:
        HK(fdct_n)(32, 5, res, coef);
        break;
    case 4:
        HK(fdct_n)(16, 4, res, coef);
        break;
#ifndef HK_AVX2
    case 3:
        HK(fdct_n)(8, 3, res, coef);
        break;
    default:
        hevc_fdct4(res, coef);
        break;
#else
    default:
        hevc_kern_base.fdct(res, log2, coef);
        break;
#endif
    }
}

/*
 * 8.6.4.2, the decoder's: residuals from the scaled coefficients @d, none of
 * which is past its column @nx or row @ny; the rows past @ny are not read
 */
static HK_ATTR void HK(idct)(const int16_t *d, int log2, int nx, int ny,
                             int16_t *res)
{
    switch (log2) {
    case 5:
        HK(idct_n)(32, d, nx, ny, res);
        break;
    case 4:
        HK(idct_n)(16, d, nx, ny, res);
        break;
#ifndef HK_AVX2
    case 3:
        HK(idct_n)(8, d, nx, ny, res);
        break;
    default:
        hevc_idct4(d, ny, res);
        break;
#else
    default:
        hevc_kern_base.idct(d, log2, nx, ny, res);
        break;
#endif
    }
}

/*
 * The levels of @size coefficients, (|c| * @qc + @offset) >> @qbits with the
 * coefficient's sign, below 2^31 before the shift; @q, if given, takes c * @qc.
 * Whether any level is not 0; without @level only that.
 */
static HK_ATTR bool HK(quant)(const int16_t *coef, const uint16_t *qc,
                              int size, uint32_t offset, int qbits,
                              int16_t *level, int32_t *q)
{
    HK(vh) any = { 0 };

    for (int i = 0; i < size; i += HK_LANES) {
        HK(vh) c = HK(load)(coef + i), neg = c >> 15, l;
        HK(sum) u = HK(mulu)((c ^ neg) - neg,
                             HK(load)((const int16_t *)qc + i));
        HK(sum) s = { (u.a + (int32_t)offset) >> qbits,
                      (u.b + (int32_t)offset) >> qbits };

        l = HK(narrow)(s);
        any |= l;
        if (level) {
            HK(store)(level + i, (l ^ neg) - neg);
        }
        if (q) {
            HK(pair) w = HK(zip)(neg, neg);
            HK(sum) n;

#if defined(CONFIG_AVX2_OPT)
            n = (HK(sum)) { (HK(vs))w.a, (HK(vs))w.b };
#else
            n = HK(mac)((HK(sum)) { { 0 } }, w, 1);
#endif
            u.a = (u.a ^ n.a) - n.a;
            u.b = (u.b ^ n.b) - n.b;
            HK(store32)(q + i, u);
        }
    }
    return !HK(zero)(any);
}

/*
 * The scaled coefficients (8.6.4.1) of @size levels a quantizer made, which
 * keeps the products in 32 bits: level * @m * @scale
 */
static HK_ATTR void HK(dequant)(const int16_t *level, const uint8_t *m,
                                int size, int32_t scale, int shift, int16_t *d)
{
    int32_t half = 1 << (shift - 1);

    for (int i = 0; i < size; i += 16) {
        for (int k = i; k < i + 16; k++) {
            int32_t v = (level[k] * (m[k] * scale) + half) >> shift;

            d[k] = MIN(MAX(v, -32768), 32767);
        }
    }
}

/* The n x n difference of @src and @pred, and the sums the levels hang on */
static inline HK_AI void HK(diff_n)(int n, const uint8_t *restrict src, int ss,
                                    const uint8_t *restrict pred, int ps,
                                    int16_t *restrict r, uint32_t *sad,
                                    uint32_t *ssd)
{
    uint32_t a = 0, b = 0;

    for (int y = 0; y < n; y++, src += ss, pred += ps, r += n) {
        for (int x = 0; x < n; x++) {
            int16_t d = src[x] - pred[x];

            r[x] = d;
            a += abs(d);
            b += d * d;
        }
    }
    *sad = a;
    *ssd = b;
}

static HK_ATTR void HK(diff)(int n, const uint8_t *src, int ss,
                             const uint8_t *pred, int ps, int16_t *r,
                             uint32_t *sad, uint32_t *ssd)
{
    HK_SIZES(n, HK(diff_n), src, ss, pred, ps, r, sad, ssd);
}

/*
 * @dst, which may be @pred: @pred with the residual @r, and its squared error
 * to @src
 */
static inline HK_AI void HK(recon_n)(int n, const uint8_t *src, int ss,
                                     const uint8_t *pred, int ps,
                                     const int16_t *r, uint8_t *dst, int ds,
                                     uint32_t *ssd)
{
    uint32_t b = 0;

    for (int y = 0; y < n; y++, src += ss, pred += ps, dst += ds, r += n) {
        QEMU_UNINITIALIZED uint8_t row[32];

        for (int x = 0; x < n; x++) {
            int16_t v = pred[x] + r[x];
            int16_t d;

            v = MIN(MAX(v, 0), 255);
            row[x] = v;
            d = src[x] - v;
            b += d * d;
        }
        memcpy(dst, row, n);
    }
    *ssd = b;
}

static HK_ATTR uint32_t HK(recon)(int n, const uint8_t *src, int ss,
                                  const uint8_t *pred, int ps,
                                  const int16_t *r, uint8_t *dst, int ds)
{
    uint32_t ssd;

    HK_SIZES(n, HK(recon_n), src, ss, pred, ps, r, dst, ds, &ssd);
    return ssd;
}

static inline HK_AI void HK(ssd_n)(int n, const uint8_t *restrict a, int as,
                                   const uint8_t *restrict b, int bs,
                                   uint32_t *ssd)
{
    uint32_t sum = 0;

    for (int y = 0; y < n; y++, a += as, b += bs) {
        for (int x = 0; x < n; x++) {
            int16_t d = a[x] - b[x];

            sum += d * d;
        }
    }
    *ssd = sum;
}

static HK_ATTR uint32_t HK(ssd)(int n, const uint8_t *a, int as,
                                const uint8_t *b, int bs)
{
    uint32_t ssd;

    HK_SIZES(n, HK(ssd_n), a, as, b, bs, &ssd);
    return ssd;
}

/*
 * SATD of an n x n block of @src against @pred (n from 8), in 8x8 transforms,
 * a quarter of the sum of each. A sum and a difference's magnitudes add up to
 * twice the larger of the two's, which saves the last butterfly
 */
static HK_ATTR uint32_t HK(satd)(const uint8_t *src, int ss,
                                 const uint8_t *pred, int ps, int n)
{
    uint32_t sum = 0;

#ifdef HK_AVX2
    if (n == 8) {
        return hevc_kern_base.satd(src, ss, pred, ps, n);
    }
#endif
    for (int by = 0; by < n; by += 8) {
        for (int bx = 0; bx < n; bx += HK_LANES) {
            HK(vh) v[8];
            HK(sum) acc = { { 0 } };
            int32_t t[2][HK_LANES / 2];

            for (int y = 0; y < 8; y++) {
                v[y] = HK(bytes)(src + (by + y) * ss + bx) -
                       HK(bytes)(pred + (by + y) * ps + bx);
            }
            for (int pass = 0; pass < 2; pass++) {
                for (int st = 4; st > pass; st >>= 1) {
                    for (int i = 0; i < 8; i++) {
                        if (!(i & st)) {
                            HK(vh) a = v[i], b = v[i + st];

                            v[i] = a + b;
                            v[i + st] = a - b;
                        }
                    }
                }
                /* the lanes of each eight to rows, in whatever order */
                for (int r = 0; r < 3 && !pass; r++) {
                    HK(vh) w[8];

                    for (int i = 0; i < 4; i++) {
                        w[2 * i] = HK_LO(v[i], v[i + 4]);
                        w[2 * i + 1] = HK_HI(v[i], v[i + 4]);
                    }
                    memcpy(v, w, sizeof(v));
                }
            }
            for (int i = 0; i < 8; i += 4) {
                HK(vh) a = HK(max)(HK(abs)(v[i]), HK(abs)(v[i + 1]));
                HK(vh) b = HK(max)(HK(abs)(v[i + 2]), HK(abs)(v[i + 3]));

                acc = HK(mac)(acc, HK(zip)(a, b), 1 | 1 << 16);
            }
            memcpy(t, &acc, sizeof(t));
#ifdef HK_AVX2
            for (int k = 0; k < 8; k += 4) {
                uint32_t s = t[0][k] + t[0][k + 1] + t[0][k + 2] + t[0][k + 3] +
                             t[1][k] + t[1][k + 1] + t[1][k + 2] + t[1][k + 3];

                sum += (2 * s + 2) >> 2;
            }
#else
            sum += (2 * (uint32_t)(t[0][0] + t[0][1] + t[0][2] + t[0][3] +
                                   t[1][0] + t[1][1] + t[1][2] + t[1][3]) + 2)
                   >> 2;
#endif
        }
    }
    return sum;
}

static const HevcKern HK(kern) = {
    .fdct = HK(fdct),
    .idct = HK(idct),
    .quant = HK(quant),
    .dequant = HK(dequant),
    .diff = HK(diff),
    .recon = HK(recon),
    .ssd = HK(ssd),
    .satd = HK(satd),
};

#undef HK_LANES
