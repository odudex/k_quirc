/*
 * K-Quirc Identification Module
 * QR code detection: flood-fill, thresholding, capstone and grid detection
 */

#include "k_quirc_internal.h"
#include <limits.h>

#define TAG "k_quirc"

/*
 * LIFO (stack) for flood-fill — uses persistent buffer from struct k_quirc
 */
typedef struct {
  xylf_t *data;
  size_t len;
  size_t capacity;
} lifo_t;

/*
 * Pixel-row scanning primitives.  The fast paths process 4 pixels per
 * iteration; they require byte-sized pixels and a little-endian target
 * (both ESP32 and typical hosts), otherwise the plain loops are used.
 */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define K_QUIRC_LE_WORD_SCAN 1
#else
#define K_QUIRC_LE_WORD_SCAN 0
#endif

/* Index of the lowest / highest non-zero byte of v != 0.  The ESP32-P4 has no
 * count-zeros instruction, so __builtin_ctz/clz would be library calls. */
ALWAYS_INLINE int low_byte(uint32_t v) {
  return (v & 0xffffu) ? ((v & 0xffu) ? 0 : 1) : ((v & 0xff0000u) ? 2 : 3);
}

ALWAYS_INLINE int high_byte(uint32_t v) {
  return (v >> 16) ? ((v >> 24) ? 3 : 2) : ((v >> 8) ? 1 : 0);
}

/* First index in [x, w) where row[index] != color; w if none.
 * The word loop uses memcpy loads, so alignment is never violated; both
 * x86 and the ESP32-P4 handle the unaligned accesses in hardware. */
ALWAYS_INLINE int row_run_end(const quirc_pixel_t *row, int x, int w,
                              quirc_pixel_t color) {
  if (K_QUIRC_LE_WORD_SCAN && sizeof(quirc_pixel_t) == 1) {
    uint32_t pat = (uint32_t)color * 0x01010101u;
    while (x + 4 <= w) {
      uint32_t v;
      memcpy(&v, row + x, 4);
      v ^= pat;
      if (v)
        return x + low_byte(v);
      x += 4;
    }
  }
  while (x < w && row[x] == color)
    x++;
  return x;
}

/* First index of the run of `color` pixels ending just before `left`:
 * scans row[left-1], row[left-2], ... while they equal color. */
ALWAYS_INLINE int row_run_start(const quirc_pixel_t *row, int left,
                                quirc_pixel_t color) {
  if (K_QUIRC_LE_WORD_SCAN && sizeof(quirc_pixel_t) == 1) {
    uint32_t pat = (uint32_t)color * 0x01010101u;
    while (left >= 4) {
      uint32_t v;
      memcpy(&v, row + left - 4, 4);
      v ^= pat;
      if (v)
        return left - 3 + high_byte(v);
      left -= 4;
    }
  }
  while (left > 0 && row[left - 1] == color)
    left--;
  return left;
}

/* First index in [x, limit] where row[index] == color; -1 if none.
 * Open-coded zero-byte scan: most spans are short, so the call overhead
 * of libc memchr would dominate. */
ALWAYS_INLINE int row_find_pixel(const quirc_pixel_t *row, int x, int limit,
                                 quirc_pixel_t color) {
  if (K_QUIRC_LE_WORD_SCAN && sizeof(quirc_pixel_t) == 1) {
    uint32_t pat = (uint32_t)color * 0x01010101u;
    while (x + 4 <= limit + 1) {
      uint32_t v;
      memcpy(&v, row + x, 4);
      v ^= pat;
      uint32_t zero = (v - 0x01010101u) & ~v & 0x80808080u;
      if (zero)
        return x + low_byte(zero);
      x += 4;
    }
  }
  for (; x <= limit; x++)
    if (row[x] == color)
      return x;
  return -1;
}

/* Last index in [limit, x] where row[index] == color; -1 if none.  The zero
 * test is the exact one: the borrow trick can flag the byte above a zero. */
ALWAYS_INLINE int row_find_pixel_back(const quirc_pixel_t *row, int x,
                                      int limit, quirc_pixel_t color) {
  if (K_QUIRC_LE_WORD_SCAN && sizeof(quirc_pixel_t) == 1) {
    uint32_t pat = (uint32_t)color * 0x01010101u;
    while (x - 3 >= limit) {
      uint32_t v;
      memcpy(&v, row + x - 3, 4);
      v ^= pat;
      uint32_t zero = ~(((v & 0x7f7f7f7fu) + 0x7f7f7f7fu) | v | 0x7f7f7f7fu);
      if (zero)
        return x - 3 + high_byte(zero);
      x -= 4;
    }
  }
  for (; x >= limit; x--)
    if (row[x] == color)
      return x;
  return -1;
}

ALWAYS_INLINE void fill_span(quirc_pixel_t *p, int len, quirc_pixel_t v) {
  if (sizeof(quirc_pixel_t) == 1 && len > 8) {
    memset(p, v, (size_t)len);
  } else {
    for (int i = 0; i < len; i++)
      p[i] = v;
  }
}

/*
 * Linear algebra routines
 */
static K_QUIRC_WARN_UNUSED_RESULT int
line_intersect(const struct quirc_point *p0, const struct quirc_point *p1,
               const struct quirc_point *q0, const struct quirc_point *q1,
               struct quirc_point *r) {
  int a = -(p1->y - p0->y);
  int b = p1->x - p0->x;
  int c = -(q1->y - q0->y);
  int d = q1->x - q0->x;
  int e = a * p1->x + b * p1->y;
  int f = c * q1->x + d * q1->y;
  int det = (a * d) - (b * c);

  if (!det)
    return 0;

  r->x = (d * e - b * f) / det;
  r->y = (-c * e + a * f) / det;
  return 1;
}

static K_QUIRC_WARN_UNUSED_RESULT int
perspective_setup(float *c, const struct quirc_point *rect, float w, float h) {
  float x0 = rect[0].x;
  float y0 = rect[0].y;
  float x1 = rect[1].x;
  float y1 = rect[1].y;
  float x2 = rect[2].x;
  float y2 = rect[2].y;
  float x3 = rect[3].x;
  float y3 = rect[3].y;

  float wden = w * (x2 * y3 - x3 * y2 + (x3 - x2) * y1 + x1 * (y2 - y3));
  float hden = h * (x2 * y3 + x1 * (y2 - y3) - x3 * y2 + (x3 - x2) * y1);

  if (fabsf(wden) < 1e-6f || fabsf(hden) < 1e-6f) {
    memset(c, 0, sizeof(float) * QUIRC_PERSPECTIVE_PARAMS);
    return 0;
  }

  c[0] = (x1 * (x2 * y3 - x3 * y2) +
          x0 * (-x2 * y3 + x3 * y2 + (x2 - x3) * y1) + x1 * (x3 - x2) * y0) /
         wden;
  c[1] = -(x0 * (x2 * y3 + x1 * (y2 - y3) - x2 * y1) - x1 * x3 * y2 +
           x2 * x3 * y1 + (x1 * x3 - x2 * x3) * y0) /
         hden;
  c[2] = x0;
  c[3] = (y0 * (x1 * (y3 - y2) - x2 * y3 + x3 * y2) + y1 * (x2 * y3 - x3 * y2) +
          x0 * y1 * (y2 - y3)) /
         wden;
  c[4] = (x0 * (y1 * y3 - y2 * y3) + x1 * y2 * y3 - x2 * y1 * y3 +
          y0 * (x3 * y2 - x1 * y2 + (x2 - x3) * y1)) /
         hden;
  c[5] = y0;
  c[6] = (x1 * (y3 - y2) + x0 * (y2 - y3) + (x2 - x3) * y1 + (x3 - x2) * y0) /
         wden;
  c[7] = (-x2 * y3 + x1 * y3 + x3 * y2 + x0 * (y1 - y2) - x3 * y1 +
          (x2 - x1) * y0) /
         hden;
  return 1;
}

static int solve_8x8_system(float A[8][8], float b[8], float x[8]) {
  for (int k = 0; k < 8; k++) {
    int max_row = k;
    float max_val = fabsf(A[k][k]);
    for (int i = k + 1; i < 8; i++) {
      if (fabsf(A[i][k]) > max_val) {
        max_val = fabsf(A[i][k]);
        max_row = i;
      }
    }

    if (max_row != k) {
      for (int j = k; j < 8; j++) {
        float tmp = A[k][j];
        A[k][j] = A[max_row][j];
        A[max_row][j] = tmp;
      }
      float tmp = b[k];
      b[k] = b[max_row];
      b[max_row] = tmp;
    }

    float pivot = A[k][k];
    if (fabsf(pivot) < 1e-10f) {
      for (int i = 0; i < 8; i++)
        x[i] = 0.0f;
      return 0;
    }

    for (int i = k + 1; i < 8; i++) {
      float factor = A[i][k] / pivot;
      for (int j = k; j < 8; j++) {
        A[i][j] -= factor * A[k][j];
      }
      b[i] -= factor * b[k];
    }
  }

  for (int i = 7; i >= 0; i--) {
    x[i] = b[i];
    for (int j = i + 1; j < 8; j++) {
      x[i] -= A[i][j] * x[j];
    }
    x[i] /= A[i][i];
  }
  return 1;
}

static K_QUIRC_WARN_UNUSED_RESULT int
perspective_setup_direct(float *c, const float img[4][2],
                         const float mod[4][2]) {
  float A[8][8];
  float b[8];

  for (int i = 0; i < 4; i++) {
    float u = mod[i][0], v = mod[i][1];
    float x = img[i][0], y = img[i][1];
    int row1 = i * 2, row2 = i * 2 + 1;

    A[row1][0] = u;
    A[row1][1] = v;
    A[row1][2] = 1.0f;
    A[row1][3] = 0.0f;
    A[row1][4] = 0.0f;
    A[row1][5] = 0.0f;
    A[row1][6] = -u * x;
    A[row1][7] = -v * x;
    b[row1] = x;

    A[row2][0] = 0.0f;
    A[row2][1] = 0.0f;
    A[row2][2] = 0.0f;
    A[row2][3] = u;
    A[row2][4] = v;
    A[row2][5] = 1.0f;
    A[row2][6] = -u * y;
    A[row2][7] = -v * y;
    b[row2] = y;
  }

  return solve_8x8_system(A, b, c);
}

/*
 * Span-based flood fill from reg->seed, recording the region's area and
 * bounding box.  Out of stack or past max_area, the area is left at 0.
 */
HOT_FUNC
static void flood_fill_seed(struct k_quirc *q, struct quirc_region *reg,
                            quirc_pixel_t from_color, quirc_pixel_t to_color,
                            int max_area) {
  int x = reg->seed.x;
  int y = reg->seed.y;

  lifo_t lifo;
  lifo.data = (xylf_t *)q->flood_fill_stack;
  lifo.len = 0;
  lifo.capacity = QUIRC_FLOOD_FILL_STACK;

  reg->count = 0;
  reg->x0 = reg->x1 = (int16_t)x;
  reg->y0 = reg->y1 = (int16_t)y;

  /* Neighbor-row scan state for the active span.  Pixels only ever change
   * away from from_color, so after returning from a child span the scan can
   * resume where it stopped instead of rescanning from `left`.  The state
   * is packed into the stack slot the original algorithm used for the
   * (otherwise unused on resume) seed x: scan >= 0 means "scanning the row
   * above, next index scan"; scan < 0 means "scanning the row below, next
   * index -scan-1". */
  int scan;
  int left, right;

  for (;;) {
    {
      quirc_pixel_t *row = q->pixels + y * q->w;

      left = row_run_start(row, x, from_color);
      right = row_run_end(row, x + 1, q->w, from_color) - 1;

      fill_span(row + left, right - left + 1, to_color);

      reg->count += right - left + 1;
      if (UNLIKELY(reg->count > max_area)) {
        reg->count = 0;
        return;
      }
      if (left < reg->x0)
        reg->x0 = (int16_t)left;
      if (right > reg->x1)
        reg->x1 = (int16_t)right;
      if (y < reg->y0)
        reg->y0 = (int16_t)y;
      if (y > reg->y1)
        reg->y1 = (int16_t)y;

      scan = left; /* start with the row above */
    }

    for (;;) {
      /* What to come back to, should a neighbour row need filling */
      bool recurse = false;
      xylf_t context = {0, (int16_t)y, (int16_t)left, (int16_t)right};

      if (lifo.len >= lifo.capacity) {
        reg->count = 0; /* out of stack */
        return;
      }

      if (scan >= 0) {
        if (y > 0) {
          const quirc_pixel_t *row = q->pixels + (y - 1) * q->w;
          int i = row_find_pixel(row, scan, right, from_color);
          if (i >= 0) {
            context.x = (int16_t)(i + 1);
            x = i;
            y = y - 1;
            recurse = true;
          }
        }
        if (!recurse)
          scan = -left - 1; /* row above done; switch to the row below */
      }

      if (!recurse && scan < 0 && y < q->h - 1) {
        const quirc_pixel_t *row = q->pixels + (y + 1) * q->w;
        int i = row_find_pixel(row, -scan - 1, right, from_color);
        if (i >= 0) {
          context.x = (int16_t)(-i - 2);
          x = i;
          y = y + 1;
          recurse = true;
        }
      }

      if (recurse) {
        lifo.data[lifo.len++] = context;
        break;
      }

      if (!lifo.len)
        return;

      context = lifo.data[--lifo.len];
      scan = context.x;
      y = context.y;
      left = context.l;
      right = context.r;
    }
  }
}

/*
 * Thresholding with Otsu's method
 */
static uint8_t otsu_threshold(uint32_t *histogram, uint32_t total) {
  float sum = 0;
  for (int i = 0; i < 256; i++) {
    sum += (float)i * histogram[i];
  }

  float sumB = 0;
  uint32_t wB = 0;
  float varMax = -1.0f;
  /* First and last level of the maximum plateau.  A strictly bimodal image
   * leaves an empty gap between its two levels, and every threshold inside
   * that gap yields the same partition and therefore the same between-class
   * variance.  Keeping only the first (or only the last) level would place
   * the threshold flush against one of the two modes, so a small adaptive
   * offset is enough to swallow that mode entirely.  Return the midpoint of
   * the plateau instead, which is the usual Otsu convention. */
  int lo = 0;
  int hi = 0;

  for (int i = 0; i < 256; i++) {
    uint32_t h = histogram[i];
    if (h == 0) {
      if (wB > 0 && wB < total && hi == i - 1 && varMax >= 0.0f)
        hi = i;
      continue;
    }
    wB += h;
    uint32_t wF = total - wB;
    if (wF == 0)
      break;

    sumB += (float)i * (float)h;
    float num = sumB * (float)total - sum * (float)wB;
    float varBetween = (num * num) / ((float)wB * (float)wF);
    if (varBetween > varMax) {
      varMax = varBetween;
      lo = i;
      hi = i;
    } else if (varBetween == varMax) {
      hi = i;
    }
  }

  return (uint8_t)((lo + hi) / 2);
}

// Percentage of image border to ignore for threshold calculation (0.0 - 0.5)
// 0.2 = ignore 20% on each edge, leaving 60% central region
#define K_QUIRC_THRESHOLD_MARGIN 0.2f

#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
static int default_threshold_offset = K_QUIRC_THRESHOLD_OFFSET_DEFAULT;
#endif

static inline int clamp_threshold(int t) {
  return (t < 0) ? 0 : (t > 255) ? 255 : t;
}

#ifdef K_QUIRC_PIE
void k_quirc_binarize_pie(uint8_t *pixels, int blocks, const uint8_t *t,
                          int t_stride);
void k_quirc_invert_pie(uint8_t *pixels, int blocks);
#define K_QUIRC_BINARIZE_ALIGN 15
#else
#define K_QUIRC_BINARIZE_ALIGN 3
#endif

/* Deferred finder candidate recorded while a freshly binarized even row is
 * still hot in L1D cache.  Drained through test_capstone() once the whole
 * frame is binarized (so flood fills and cross-checks see rows below). */
#define K_QUIRC_FINDER_CAND_MAX 384

struct finder_cand {
  int16_t x;
  int16_t y;
  int16_t pb[5];
};

/* Check 1:1:3:1:1 finder ratio for a completed run ending at white pixel x.
 * Each ring and gap must be within 3/4 of a module of one module, the stone
 * within 3/4 of a module of three.  The module is a quarter of the two rings
 * and two gaps together, a sum that stays put when the threshold fattens the
 * dark runs, since a ring gains what the gap beside it loses.
 *
 * Runs are compared at 16 times their length so the module keeps its
 * fraction.  Rounded down to whole pixels, a module of 2.75 counted as 2 and
 * the stone had to be 5 to 7 pixels: the 9 of a finder narrowed by tilt
 * failed on every row. */
ALWAYS_INLINE bool finder_ratio_match(int r0, int r1, int r2, int r3, int r4) {
  if (r2 <= r1 || r2 <= r3)
    return false;
  int sum = r0 + r1 + r3 + r4; /* four modules: 16 * run against sum */
  int lo = sum, hi = 7 * sum;  /* 1/4 and 7/4 of a module */
  int lo3 = 9 * sum, hi3 = 15 * sum;
  return 16 * r0 >= lo && 16 * r0 <= hi && 16 * r1 >= lo && 16 * r1 <= hi &&
         16 * r2 >= lo3 && 16 * r2 <= hi3 && 16 * r3 >= lo && 16 * r3 <= hi &&
         16 * r4 >= lo && 16 * r4 <= hi;
}

/* Word-resident run scanner on a strictly binary row (pixels in {0, 1}),
 * called immediately after binarize_row() while the row sits in L1D cache.
 * Skips aligned 4-pixel solid runs in one comparison and decodes mixed words
 * in-register without unaligned reloads. */
HOT_FUNC
static void finder_scan_binary_row(const quirc_pixel_t *row, int w, int y,
                                   struct finder_cand *cands, int max_cands,
                                   int *cand_count, int *overflow_y) {
  if (w <= 0)
    return;

  uint32_t cur = row[0] != QUIRC_PIXEL_WHITE;
  uint32_t solid = cur ? 0x01010101u : 0u;
  int start = 0;
  int run_count = 0;
  int r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0;
  int x = 0;

#define EMIT_BIN_TRANSITION(pos, next_dark)                                    \
  do {                                                                         \
    r0 = r1;                                                                   \
    r1 = r2;                                                                   \
    r2 = r3;                                                                   \
    r3 = r4;                                                                   \
    r4 = (pos) - start;                                                        \
    run_count++;                                                               \
    if (!(next_dark) && run_count >= 5 &&                                      \
        UNLIKELY(finder_ratio_match(r0, r1, r2, r3, r4))) {                    \
      if (*cand_count >= max_cands) {                                          \
        *overflow_y = y;                                                       \
        return;                                                                \
      }                                                                        \
      struct finder_cand *fc = &cands[(*cand_count)++];                        \
      fc->x = (int16_t)(pos);                                                  \
      fc->y = (int16_t)y;                                                      \
      fc->pb[0] = (int16_t)r0;                                                 \
      fc->pb[1] = (int16_t)r1;                                                 \
      fc->pb[2] = (int16_t)r2;                                                 \
      fc->pb[3] = (int16_t)r3;                                                 \
      fc->pb[4] = (int16_t)r4;                                                 \
    }                                                                          \
    cur = (next_dark);                                                         \
    solid ^= 0x01010101u;                                                      \
    start = (pos);                                                             \
  } while (0)

  if (K_QUIRC_LE_WORD_SCAN && sizeof(quirc_pixel_t) == 1) {
    for (; x < w && ((uintptr_t)(row + x) & 3); x++) {
      uint32_t px = row[x];
      if (px != cur)
        EMIT_BIN_TRANSITION(x, px);
    }

    for (; x + 4 <= w; x += 4) {
      uint32_t v;
      memcpy(&v, row + x, 4);
      if (v == solid)
        continue;
      if (v == (solid ^ 0x01010101u)) {
        EMIT_BIN_TRANSITION(x, cur ^ 1u);
        continue;
      }

      uint32_t b0 = v & 0xffu;
      if (b0 != cur)
        EMIT_BIN_TRANSITION(x, b0);
      uint32_t b1 = (v >> 8) & 0xffu;
      if (b1 != cur)
        EMIT_BIN_TRANSITION(x + 1, b1);
      uint32_t b2 = (v >> 16) & 0xffu;
      if (b2 != cur)
        EMIT_BIN_TRANSITION(x + 2, b2);
      uint32_t b3 = v >> 24;
      if (b3 != cur)
        EMIT_BIN_TRANSITION(x + 3, b3);
    }
  }

  for (; x < w; x++) {
    uint32_t px = row[x] != QUIRC_PIXEL_WHITE;
    if (px != cur)
      EMIT_BIN_TRANSITION(x, px);
  }

#undef EMIT_BIN_TRANSITION
}

/* Binarize a span against a constant threshold, t in 0..255, four pixels at
 * a time.  With H the top bit of every byte, (v | H) - (t & ~H) cannot borrow
 * between bytes and leaves in each top bit whether the pixel's low seven bits
 * reach the threshold's; the two top bits settle the rest. */
ALWAYS_INLINE void binarize_span(quirc_pixel_t *p, int len, int t) {
  int i = 0;

  if (K_QUIRC_LE_WORD_SCAN && sizeof(quirc_pixel_t) == 1) {
    /* Pixel by pixel up to a boundary: the vector unit needs one, and an
     * unaligned word load and store costs the ESP32-P4 a third more */
    for (; i < len && ((uintptr_t)(p + i) & K_QUIRC_BINARIZE_ALIGN); i++)
      p[i] = (p[i] < t) ? QUIRC_PIXEL_BLACK : QUIRC_PIXEL_WHITE;

#ifdef K_QUIRC_PIE
    if (len - i >= 16) {
      uint8_t t8 = (uint8_t)t;
      k_quirc_binarize_pie(p + i, (len - i) / 16, &t8, 0);
      i += (len - i) & ~15;
    }
#endif

    const uint32_t H = 0x80808080u;
    const uint32_t t_low = (uint32_t)(t & 0x7f) * 0x01010101u;
    const uint32_t t_high = (t & 0x80) ? ~(uint32_t)0 : 0;

    for (; i + 4 <= len; i += 4) {
      uint32_t v;
      memcpy(&v, p + i, 4);
      uint32_t reaches = (v | H) - t_low;
      uint32_t below = (~v & ~reaches) | (t_high & ~(v & reaches));
      v = (below & H) >> 7;
      memcpy(p + i, &v, 4);
    }
  }
  for (; i < len; i++)
    p[i] = (p[i] < t) ? QUIRC_PIXEL_BLACK : QUIRC_PIXEL_WHITE;
}

/* Histogram of every other pixel of every other row, which places Otsu's
 * threshold just as well.  Returns the number of samples. */
static uint32_t histogram_rect(const quirc_pixel_t *pixels, int stride, int x0,
                               int y0, int x1, int y1, uint32_t *hist) {
  uint32_t samples = 0;

  memset(hist, 0, 256 * sizeof(uint32_t));
  for (int y = y0; y < y1; y += 2) {
    const quirc_pixel_t *row = pixels + y * stride;
    for (int x = x0; x < x1; x += 2)
      hist[row[x]]++;
    samples += (uint32_t)(x1 - x0 + 1) / 2;
  }
  return samples;
}

#ifdef K_QUIRC_BILINEAR_THRESHOLD
/*
 * The threshold follows the image's white level, measured per block of a mesh
 * and interpolated between the blocks' centres.
 *
 * A screen read at an angle through an uncorrected lens can show its far
 * corner at half the white level of its centre, and that corner is the one
 * without a finder.  Otsu's threshold of the centre, which sets the operating
 * point, is therefore scaled by how the white level found locally compares
 * with the centre's.  Under even light that is the centre's threshold
 * everywhere.
 */
#define THRESHOLD_MAX_GRID 8
#define THRESHOLD_MIN_BLOCK 64
/* The least a fixed grid's blocks may shrink to: a 32-pixel block, sampled
 * every third pixel, still puts two pixels in its white tail */
#define THRESHOLD_FIXED_MIN_BLOCK 32
#define THRESHOLD_BINS 64
#define THRESHOLD_BIN_SHIFT 2
#define THRESHOLD_SAMPLE_STEP 3
#define THRESHOLD_SAME_LIGHT 2
#define THRESHOLD_CELL 16
#define THRESHOLD_MAX_CELLS (K_QUIRC_MAX_IMAGE_DIM / THRESHOLD_CELL + 2)

#if K_QUIRC_THRESHOLD_GRID < 0 || K_QUIRC_THRESHOLD_GRID > THRESHOLD_MAX_GRID
#error "K_QUIRC_THRESHOLD_GRID must be 0 (derived) or 1 to 8"
#endif

static int threshold_grid(int dim) {
  int blocks = dim / THRESHOLD_MIN_BLOCK;

  if (K_QUIRC_THRESHOLD_GRID > 0) {
    blocks = K_QUIRC_THRESHOLD_GRID;
    if (blocks > dim / THRESHOLD_FIXED_MIN_BLOCK)
      blocks = dim / THRESHOLD_FIXED_MIN_BLOCK;
  }
  return blocks < 1                    ? 1
         : blocks > THRESHOLD_MAX_GRID ? THRESHOLD_MAX_GRID
                                       : blocks;
}

/* The bin a 64th of a histogram's samples lie beyond, from the top or from the
 * bottom.  Blur dims a lone white module but not the widest white a region
 * holds, so the top one is its white level whatever the size of its features,
 * quiet zone and dense data alike. */
static int histogram_tail(const uint32_t *hist, int bins, uint32_t total,
                          bool top) {
  uint32_t beyond = 0;
  int i = top ? bins - 1 : 0;
  int last = top ? 0 : bins - 1;
  int step = top ? -1 : 1;

  while (i != last && (beyond += hist[i]) * 64 < total)
    i += step;
  return i;
}

static int histogram_tail16(const uint16_t *hist, int bins, uint32_t total,
                            bool top) {
  uint32_t beyond = 0;
  int i = top ? bins - 1 : 0;
  int last = top ? 0 : bins - 1;
  int step = top ? -1 : 1;

  while (i != last && (beyond += hist[i]) * 64 < total)
    i += step;
  return i;
}

/* Where along a mesh of `blocks` blocks of `size` a position falls: the block
 * whose centre precedes it, and how far towards the next it is, of 256.
 * Constant beyond the outermost centres. */
static void threshold_mesh_at(int pos, int size, int blocks, int *block,
                              int *weight) {
  int at = (pos * 256 - size * 128) / size;

  if (at < 0)
    at = 0;
  if (at > (blocks - 1) * 256)
    at = (blocks - 1) * 256;
  *block = at >> 8;
  *weight = at & 255;
}

/* Binarize a row whose threshold is t[k] over its k-th run of 16 pixels.  The
 * runs are laid on 16-byte boundaries of memory, where the vector unit works,
 * so they start up to 15 pixels into the row; the threshold hardly changes
 * over that. */
ALWAYS_INLINE void binarize_row(quirc_pixel_t *row, int w, const uint8_t *t) {
  int head = (int)(-(uintptr_t)row & (THRESHOLD_CELL - 1));

  if (head > w)
    head = w;
  int blocks = (w - head) / THRESHOLD_CELL;
  int tail = head + blocks * THRESHOLD_CELL;
  const uint8_t *cell = t + (head + THRESHOLD_CELL / 2) / THRESHOLD_CELL;

  binarize_span(row, head, t[0]);
#ifdef K_QUIRC_PIE
  if (blocks && sizeof(quirc_pixel_t) == 1) {
    k_quirc_binarize_pie(row + head, blocks, cell, 1);
  } else
#endif
  {
    for (int b = 0; b < blocks; b++)
      binarize_span(row + head + b * THRESHOLD_CELL, THRESHOLD_CELL, cell[b]);
  }
  binarize_span(row + tail, w - tail, cell[blocks]);
}

/* Sample each mesh block's 1/64th light and dark tails into local_bin/dark_bin.
 * When center_hist is non-NULL, the central Otsu histogram is accumulated from
 * the same pixel loads in a single pass. */
ALWAYS_INLINE void
measure_white_level_blocks(const struct k_quirc *q, int gx, int gy, int bw,
                           int bh, uint8_t *local_bin, uint8_t *dark_bin,
                           uint32_t *center_hist, uint32_t *center_samples) {
  int w = q->w;
  int h = q->h;
  const quirc_pixel_t *pixels = q->pixels;
  int margin_x = (int)(w * K_QUIRC_THRESHOLD_MARGIN);
  int margin_y = (int)(h * K_QUIRC_THRESHOLD_MARGIN);
  int cx1 = w - margin_x;
  int cy1 = h - margin_y;

  /* A block's bins are 16 bits wide.  Derived from the image a block is 160
   * pixels a side at most and takes under 3,000 samples, but a fixed grid of
   * one block makes it the whole frame, and past 768 pixels a side every third
   * pixel of an evenly lit page wraps a bin.  Such blocks are sampled more
   * sparsely: the tails wanted are of a 64th of the samples, however many. */
  int step = THRESHOLD_SAMPLE_STEP;
  while (((bw + step - 1) / step) * ((bh + step - 1) / step) > UINT16_MAX)
    step++;

  uint32_t samples = 0;

  /* A row of blocks at a time: its histograms fit the stack and the cache */
  for (int by = 0; by < gy; by++) {
    uint16_t hist[THRESHOLD_MAX_GRID][THRESHOLD_BINS];
    int y1 = (by + 1) * bh < h ? (by + 1) * bh : h;

    memset(hist, 0, sizeof(hist));
    for (int y = by * bh; y < y1; y += step) {
      const quirc_pixel_t *row = pixels + y * w;
      bool in_cy = center_hist && (y >= margin_y && y < cy1);
      for (int bx = 0; bx < gx; bx++) {
        uint16_t *block = hist[bx];
        int x0 = bx * bw;
        int x1 = x0 + bw < w ? x0 + bw : w;
        if (!in_cy || x1 <= margin_x || x0 >= cx1) {
          int x = x0;
          int s4 = step * 4;
          for (; x + s4 <= x1; x += s4) {
            block[row[x] >> THRESHOLD_BIN_SHIFT]++;
            block[row[x + step] >> THRESHOLD_BIN_SHIFT]++;
            block[row[x + step * 2] >> THRESHOLD_BIN_SHIFT]++;
            block[row[x + step * 3] >> THRESHOLD_BIN_SHIFT]++;
          }
          for (; x < x1; x += step)
            block[row[x] >> THRESHOLD_BIN_SHIFT]++;
        } else if (x0 >= margin_x && x1 <= cx1) {
          int x = x0;
          for (; x < x1; x += step) {
            quirc_pixel_t p = row[x];
            block[p >> THRESHOLD_BIN_SHIFT]++;
            center_hist[p]++;
          }
          samples += (uint32_t)((x1 - x0 + step - 1) / step);
        } else {
          for (int x = x0; x < x1; x += step) {
            quirc_pixel_t p = row[x];
            block[p >> THRESHOLD_BIN_SHIFT]++;
            if (x >= margin_x && x < cx1) {
              center_hist[p]++;
              samples++;
            }
          }
        }
      }
    }

    for (int bx = 0; bx < gx; bx++) {
      uint32_t total = 0;
      for (int i = 0; i < THRESHOLD_BINS; i++)
        total += hist[bx][i];
      local_bin[by * gx + bx] =
          (uint8_t)histogram_tail16(hist[bx], THRESHOLD_BINS, total, true);
      dark_bin[by * gx + bx] =
          (uint8_t)histogram_tail16(hist[bx], THRESHOLD_BINS, total, false);
    }
  }

  if (center_samples)
    *center_samples = samples;
}

/* Scale per-block thresholds from measured local/dark bins, fill empty blocks
 * from neighbours, then binarize every row.  When `cands` is non-NULL, even
 * rows are scanned for finder candidates right after binarization while the
 * row is still hot in L1D cache. */
HOT_FUNC
static void binarize_from_block_levels(struct k_quirc *q, int gx, int gy,
                                       int bw, int bh, const uint8_t *local_bin,
                                       const uint8_t *dark_bin, int t,
                                       int white, int offset,
                                       struct finder_cand *cands, int max_cands,
                                       int *cand_count, int *overflow_y) {
  int w = q->w;
  int h = q->h;
  quirc_pixel_t *pixels = q->pixels;
  int16_t t_local[THRESHOLD_MAX_GRID * THRESHOLD_MAX_GRID];
  int16_t t_block[THRESHOLD_MAX_GRID * THRESHOLD_MAX_GRID];

  bool uniform = true;
  for (int idx = 0; idx < gx * gy; idx++) {
    int local = local_bin[idx];
    int dark = dark_bin[idx];
    int level = t;
    /* Without both classes a block is background or quiet zone, whose level
     * says nothing of the light on the code.  Within two bins of the centre's
     * it is the same light, measured twice.  Only dimmer is followed: the
     * centre's threshold already clears anything brighter. */
    if (2 * dark > local)
      level = -1;
    else if (white - local > THRESHOLD_SAME_LIGHT) {
      level = t * (2 * local + 1) / (2 * white + 1);
      uniform = false;
    }
    t_local[idx] = (int16_t)level;
  }

  /* Every block keeps the centre's threshold under even light, so skip the
   * mesh fill and per-cell interpolation and binarize whole rows at once. */
  if (uniform) {
    int level = clamp_threshold(t + offset);
    for (int y = 0; y < h; y++) {
      quirc_pixel_t *row = pixels + y * w;
      binarize_span(row, w, level);
      if (cands && !(y & 1) && *overflow_y < 0)
        finder_scan_binary_row(row, w, y, cands, max_cands, cand_count,
                               overflow_y);
    }
    return;
  }

  /* Empty blocks take after the blocks around them, or failing any, the centre
   */
  for (int by = 0; by < gy; by++) {
    for (int bx = 0; bx < gx; bx++) {
      int sum = 0;
      int n = 0;

      t_block[by * gx + bx] = t_local[by * gx + bx];
      if (t_local[by * gx + bx] >= 0)
        continue;
      for (int ny = by - 1; ny <= by + 1; ny++) {
        for (int nx = bx - 1; nx <= bx + 1; nx++) {
          if (nx < 0 || ny < 0 || nx >= gx || ny >= gy ||
              t_local[ny * gx + nx] < 0)
            continue;
          sum += t_local[ny * gx + nx];
          n++;
        }
      }
      t_block[by * gx + bx] = (int16_t)(n ? sum / n : t);
    }
  }

  /* Each 16-pixel cell of a row lies between the same two columns of blocks
   * whatever the row */
  uint8_t cell_block[THRESHOLD_MAX_CELLS];
  uint8_t cell_weight[THRESHOLD_MAX_CELLS];
  uint8_t cell_t[THRESHOLD_MAX_CELLS];
  int cells = w / THRESHOLD_CELL + 2;

  for (int k = 0; k < cells; k++) {
    int block, weight;
    threshold_mesh_at(k * THRESHOLD_CELL + THRESHOLD_CELL / 2, bw, gx, &block,
                      &weight);
    cell_block[k] = (uint8_t)block;
    cell_weight[k] = (uint8_t)weight;
  }

  for (int y = 0; y < h; y++) {
    /* The thresholds move a level or two in four rows */
    if ((y & 3) == 0) {
      int column[THRESHOLD_MAX_GRID + 1];
      int block, weight;

      threshold_mesh_at(y + 2, bh, gy, &block, &weight);
      const int16_t *upper = t_block + block * gx;
      const int16_t *lower =
          t_block + (block + 1 < gy ? block + 1 : block) * gx;
      for (int bx = 0; bx < gx; bx++)
        column[bx] = upper[bx] * (256 - weight) + lower[bx] * weight;
      column[gx] = column[gx - 1];

      for (int k = 0; k < cells; k++) {
        int b = cell_block[k];
        int level = (column[b] * (256 - cell_weight[k]) +
                     column[b + 1] * cell_weight[k]) >>
                    16;
        cell_t[k] = (uint8_t)clamp_threshold(level + offset);
      }
    }
    quirc_pixel_t *row = pixels + y * w;
    binarize_row(row, w, cell_t);
    if (cands && !(y & 1) && *overflow_y < 0)
      finder_scan_binary_row(row, w, y, cands, max_cands, cand_count,
                             overflow_y);
  }
}

/* Single-pass combined Otsu center histogram + white-level block histograms,
 * followed by row binarization fused with even-row finder scanning. */
HOT_FUNC
static void threshold_and_scan_even(struct k_quirc *q,
                                    struct finder_cand *cands, int max_cands,
                                    int *cand_count, int *overflow_y) {
  int w = q->w;
  int h = q->h;
  int gx = threshold_grid(w);
  int gy = threshold_grid(h);
  int bw = (w + gx - 1) / gx;
  int bh = (h + gy - 1) / gy;
  uint32_t center_hist[256];
  uint32_t center_samples = 0;
  uint8_t local_bin[THRESHOLD_MAX_GRID * THRESHOLD_MAX_GRID];
  uint8_t dark_bin[THRESHOLD_MAX_GRID * THRESHOLD_MAX_GRID];

  memset(center_hist, 0, sizeof(center_hist));
  measure_white_level_blocks(q, gx, gy, bw, bh, local_bin, dark_bin,
                             center_hist, &center_samples);

  /* Fallback on tiny frames where `step` skipped the central margin */
  if (UNLIKELY(center_samples == 0)) {
    int margin_x = (int)(w * K_QUIRC_THRESHOLD_MARGIN);
    int margin_y = (int)(h * K_QUIRC_THRESHOLD_MARGIN);
    center_samples = histogram_rect(q->pixels, w, margin_x, margin_y,
                                    w - margin_x, h - margin_y, center_hist);
  }

  int t = otsu_threshold(center_hist, center_samples);
  int white = histogram_tail(center_hist, 256, center_samples, true) >>
              THRESHOLD_BIN_SHIFT;
  int offset = 0;
#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
  offset = q->threshold_offset;
#endif

  binarize_from_block_levels(q, gx, gy, bw, bh, local_bin, dark_bin, t, white,
                             offset, cands, max_cands, cand_count, overflow_y);
}
#endif /* K_QUIRC_BILINEAR_THRESHOLD */

#ifndef K_QUIRC_BILINEAR_THRESHOLD
HOT_FUNC
static void threshold_and_scan_even(struct k_quirc *q,
                                    struct finder_cand *cands, int max_cands,
                                    int *cand_count, int *overflow_y) {
  int w = q->w;
  int h = q->h;
  int margin_x = (int)(w * K_QUIRC_THRESHOLD_MARGIN);
  int margin_y = (int)(h * K_QUIRC_THRESHOLD_MARGIN);
  uint32_t histogram[256];
  uint32_t sampled_pixels = histogram_rect(
      q->pixels, w, margin_x, margin_y, w - margin_x, h - margin_y, histogram);
  int t = otsu_threshold(histogram, sampled_pixels);
  int offset = 0;

#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
  offset = q->threshold_offset;
#endif
  int level = clamp_threshold(t + offset);
  for (int y = 0; y < h; y++) {
    quirc_pixel_t *row = q->pixels + y * w;
    binarize_span(row, w, level);
    if (cands && !(y & 1) && *overflow_y < 0)
      finder_scan_binary_row(row, w, y, cands, max_cands, cand_count,
                             overflow_y);
  }
}
#endif

#ifdef K_QUIRC_INVERTED_RETRY
/*
 * Turn the binarized frame into its negative: light becomes ink, and ink of
 * whatever region label becomes light.
 *
 * A light-on-dark code is read off the binarization already made rather than
 * off the grey levels again, for two reasons.  The grey levels are gone: the
 * labels share the image's buffer unless they are 16 bits wide, so by now it
 * holds this very binarization.  And nothing would be gained from them: where
 * a blurred edge crosses the threshold does not depend on which side is called
 * ink, so the boundary that suits one polarity suits the other.
 */
static void invert_binarized(struct k_quirc *q) {
  quirc_pixel_t *p = q->pixels;
  size_t n = (size_t)q->w * (size_t)q->h;
  size_t i = 0;

  if (sizeof(quirc_pixel_t) == 1) {
#ifdef K_QUIRC_PIE
    for (; i < n && ((uintptr_t)(p + i) & 15); i++)
      p[i] = p[i] ? QUIRC_PIXEL_WHITE : QUIRC_PIXEL_BLACK;
    if (n - i >= 16) {
      int blocks = (int)((n - i) / 16);
      k_quirc_invert_pie(p + i, blocks);
      i += (size_t)blocks * 16;
    }
#endif
    /* Four pixels at a time: the top bit of a byte of `nonzero` is set where
     * the pixel is, exactly - no carry leaves a byte */
    const uint32_t L = 0x7f7f7f7fu;

    for (; i + 4 <= n; i += 4) {
      uint32_t v;
      memcpy(&v, p + i, 4);
      uint32_t nonzero = ((v & L) + L) | v;
      v = (~nonzero & ~L) >> 7;
      memcpy(p + i, &v, 4);
    }
  }
  for (; i < n; i++)
    p[i] = p[i] ? QUIRC_PIXEL_WHITE : QUIRC_PIXEL_BLACK;
}
#endif

HOT_FUNC
static int region_code_capped(struct k_quirc *q, int x, int y, int max_area) {
  int pixel;
  struct quirc_region *box;
  int region;

  if (x < 0 || y < 0 || x >= q->w || y >= q->h)
    return -1;

  pixel = q->pixels[y * q->w + x];

  /* A fill that ran out of stack or exceeded its cap leaves its pixels
   * labelled and its area at 0.  That is no region when the fill gives up,
   * below, and none when the label is met again: whatever bounds an area
   * would otherwise pass it. */
  if (pixel >= QUIRC_PIXEL_REGION)
    return q->regions[pixel].count ? pixel : -1;

  if (pixel == QUIRC_PIXEL_WHITE)
    return -1;

  if (q->num_regions >= QUIRC_MAX_REGIONS)
    return -1;

  region = q->num_regions;
  box = &q->regions[q->num_regions++];

  memset(box, 0, sizeof(*box));

  box->seed.x = x;
  box->seed.y = y;
  box->capstone = -1;

  flood_fill_seed(q, box, pixel, region, max_area);
  return box->count ? region : -1;
}

static inline int region_code(struct k_quirc *q, int x, int y) {
  return region_code_capped(q, x, y, INT_MAX);
}

/* A corner search: the best score and every point that reached it.  Blur
 * flattens a corner into a short diagonal whose points tie on a projection;
 * the corner is their centre rather than whichever came first.  Distances can
 * tie between two different corners, so there the first point stands. */
struct corner_score {
  int best;
  int ties;
  struct quirc_point sum;
};

static void corner_offer(struct corner_score *c, int score, int x, int y,
                         bool average) {
  if (score < c->best || (score == c->best && !average))
    return;
  if (score > c->best) {
    c->best = score;
    c->ties = 0;
    c->sum.x = 0;
    c->sum.y = 0;
  }
  c->ties++;
  c->sum.x += x;
  c->sum.y += y;
}

static void corner_take(const struct corner_score *c, struct quirc_point *p) {
  if (!c->ties)
    return;
  p->x = (c->sum.x + c->ties / 2) / c->ties;
  p->y = (c->sum.y + c->ties / 2) / c->ties;
}

/* Offer both ends of every row of a region.  What a corner maximizes - a
 * distance, a projection - is convex along a row, so nothing between a row's
 * outermost pixels can beat them, and no flood fill is needed to visit them.
 * With `far`, scores are distances from ref; otherwise projections on the
 * axis ref and its normal, one per corner. */
static void region_corners(const struct k_quirc *q, int rcode,
                           const struct quirc_point *ref, bool far,
                           struct corner_score *corners) {
  const struct quirc_region *reg = &q->regions[rcode];

  for (int y = reg->y0; y <= reg->y1; y++) {
    const quirc_pixel_t *row = q->pixels + y * q->w;
    int xs[2];
    xs[0] = row_find_pixel(row, reg->x0, reg->x1, (quirc_pixel_t)rcode);
    if (xs[0] < 0)
      continue;
    xs[1] = row_find_pixel_back(row, reg->x1, xs[0], (quirc_pixel_t)rcode);

    for (int i = 0; i < 2; i++) {
      if (far) {
        int dx = xs[i] - ref->x;
        int dy = y - ref->y;
        corner_offer(&corners[0], dx * dx + dy * dy, xs[i], y, false);
      } else {
        int up = xs[i] * ref->x + y * ref->y;
        int rt = xs[i] * -ref->y + y * ref->x;
        corner_offer(&corners[0], up, xs[i], y, true);
        corner_offer(&corners[1], rt, xs[i], y, true);
        corner_offer(&corners[2], -up, xs[i], y, true);
        corner_offer(&corners[3], -rt, xs[i], y, true);
      }
    }
  }
}

#define CORNER_ROW_CACHE 256

static void find_region_corners(struct k_quirc *q, int rcode,
                                const struct quirc_point *ref,
                                struct quirc_point *corners) {
  const struct quirc_region *reg = &q->regions[rcode];
  int h = reg->y1 - reg->y0 + 1;
  struct corner_score score[4] = {{.best = -1}};
  struct quirc_point far = *ref;

  /* The point farthest from the reference, which is inside the stone, is a
   * corner; the axis through the two picks out all four.  Cache each row's
   * outermost pixels on the first pass so the second pass does not rescan
   * the region from memory. */
  if (h > 0 && h <= CORNER_ROW_CACHE) {
    int16_t lx[CORNER_ROW_CACHE], rx[CORNER_ROW_CACHE];
    for (int r = 0; r < h; r++) {
      int y = reg->y0 + r;
      const quirc_pixel_t *row = q->pixels + y * q->w;
      int x0 = row_find_pixel(row, reg->x0, reg->x1, (quirc_pixel_t)rcode);
      lx[r] = (int16_t)x0;
      if (x0 < 0)
        continue;
      int x1 = row_find_pixel_back(row, reg->x1, x0, (quirc_pixel_t)rcode);
      rx[r] = (int16_t)x1;
      int dx0 = x0 - ref->x, dy = y - ref->y;
      corner_offer(&score[0], dx0 * dx0 + dy * dy, x0, y, false);
      int dx1 = x1 - ref->x;
      corner_offer(&score[0], dx1 * dx1 + dy * dy, x1, y, false);
    }
    corner_take(&score[0], &far);
    far.x -= ref->x;
    far.y -= ref->y;

    for (int i = 0; i < 4; i++) {
      score[i].best = INT_MIN;
      score[i].ties = 0;
    }
    for (int r = 0; r < h; r++) {
      int x0 = lx[r];
      if (x0 < 0)
        continue;
      int x1 = rx[r];
      int y = reg->y0 + r;
      int xs[2] = {x0, x1};
      for (int i = 0; i < 2; i++) {
        int up = xs[i] * far.x + y * far.y;
        int rt = xs[i] * -far.y + y * far.x;
        corner_offer(&score[0], up, xs[i], y, true);
        corner_offer(&score[1], rt, xs[i], y, true);
        corner_offer(&score[2], -up, xs[i], y, true);
        corner_offer(&score[3], -rt, xs[i], y, true);
      }
    }
    for (int i = 0; i < 4; i++)
      corner_take(&score[i], &corners[i]);
    return;
  }

  region_corners(q, rcode, ref, true, score);
  corner_take(&score[0], &far);
  far.x -= ref->x;
  far.y -= ref->y;

  for (int i = 0; i < 4; i++) {
    score[i].best = INT_MIN;
    score[i].ties = 0;
  }
  region_corners(q, rcode, &far, false, score);
  for (int i = 0; i < 4; i++)
    corner_take(&score[i], &corners[i]);
}

#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
/*
 * Measure how far binarization has moved the black/white boundary, using the
 * finder pattern as a built-in calibration target.
 *
 * A finder is 7x7 modules of known composition: a 3x3 black stone, a
 * one-module white ring, and a one-module black ring.  If binarization
 * dilates black by d modules, then in units of module area
 *
 *     white = 16 - 32d          ring = 24 + 48d
 *
 * Both are exactly linear -- the white ring is squeezed from both sides while
 * the outer ring grows on both, and the quadratic terms cancel -- so
 * eliminating the unknown module area between them leaves
 *
 *     d = (2*ring - 3*white) / (4*ring + 6*white)
 *
 * independent of scale, focus and viewing angle.  Counted per capstone during
 * detection, so a single finder steers the next frame even when no grid forms.
 */
static void accumulate_dilation(struct k_quirc *q, int ring_code,
                                const struct quirc_point *corners) {
  int x0 = corners[0].x, x1 = corners[0].x;
  int y0 = corners[0].y, y1 = corners[0].y;

  for (int i = 1; i < 4; i++) {
    if (corners[i].x < x0)
      x0 = corners[i].x;
    if (corners[i].x > x1)
      x1 = corners[i].x;
    if (corners[i].y < y0)
      y0 = corners[i].y;
    if (corners[i].y > y1)
      y1 = corners[i].y;
  }
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 >= q->w)
    x1 = q->w - 1;
  if (y1 >= q->h)
    y1 = q->h - 1;

  const quirc_pixel_t code = (quirc_pixel_t)ring_code;
  uint32_t ring = 0;
  uint32_t white = 0;

  /* The measure is a ratio of areas, so some thirty rows serve as well as
   * all of them; a large finder has hundreds. */
  int step = (y1 - y0) / 32 + 1;

  for (int y = y0; y <= y1; y += step) {
    const quirc_pixel_t *row = q->pixels + (size_t)y * q->w;
    uint32_t pending = 0;
    bool inside = false;

    /* A white run only counts once another ring pixel closes it, so the run
     * trailing off the right of the finder is simply never banked.  That
     * settles the row in one pass, with no need to locate its extents first. */
    for (int x = x0; x <= x1; x++) {
      quirc_pixel_t p = row[x];
      if (p == code) {
        ring++;
        if (inside)
          white += pending;
        inside = true;
        pending = 0;
      } else if (inside && p == QUIRC_PIXEL_WHITE) {
        pending++;
      }
    }
  }

  q->dilation_ring += ring;
  q->dilation_white += white;
}
#endif /* K_QUIRC_ADAPTIVE_THRESHOLD */

static void record_capstone(struct k_quirc *q, int ring, int stone) {
  struct quirc_region *stone_reg = &q->regions[stone];
  struct quirc_region *ring_reg = &q->regions[ring];
  struct quirc_capstone *capstone;
  int cs_index;

  if (q->num_capstones >= QUIRC_MAX_CAPSTONES)
    return;

  cs_index = q->num_capstones;
  capstone = &q->capstones[q->num_capstones++];

  memset(capstone, 0, sizeof(*capstone));

  capstone->qr_grid = -1;
  capstone->ring = ring;
  capstone->stone = stone;
  stone_reg->capstone = cs_index;
  ring_reg->capstone = cs_index;

  find_region_corners(q, ring, &stone_reg->seed, capstone->corners);
  if (!perspective_setup(capstone->c, capstone->corners, 7.0f, 7.0f)) {
    stone_reg->capstone = -1;
    ring_reg->capstone = -1;
    q->num_capstones = cs_index;
    return;
  }
  perspective_map(capstone->c, 3.5f, 3.5f, &capstone->center);

#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
  accumulate_dilation(q, ring, capstone->corners);
#endif
}

/* Length of the dark (or light) run from (x, y) along (dx, dy), excluding
 * (x, y) itself, stopping once `limit` steps are reached. */
ALWAYS_INLINE int line_run_bounded(const struct k_quirc *q, int x, int y,
                                   int dx, int dy, bool dark, int limit) {
  const quirc_pixel_t *p = q->pixels + y * q->w + x;
  int stride = dy * q->w + dx;
  int room_x = dx > 0 ? q->w - 1 - x : dx < 0 ? x : INT_MAX;
  int room_y = dy > 0 ? q->h - 1 - y : dy < 0 ? y : INT_MAX;
  int room = room_x < room_y ? room_x : room_y;
  if (room > limit)
    room = limit;
  int n = 0;

  if (dark) {
    while (n < room && p[stride] != QUIRC_PIXEL_WHITE) {
      p += stride;
      n++;
    }
  } else {
    while (n < room && p[stride] == QUIRC_PIXEL_WHITE) {
      p += stride;
      n++;
    }
  }
  return n;
}

/* Does the line through (x, y) along (dx, dy) read a finder's 1:1:3:1:1, with
 * (x, y) in the stone?  `mid` gets the stone's middle, in steps from (x, y),
 * and `stone_len` gets run[2].
 *
 * Dense data matches a row by chance hundreds of times a frame; each match
 * cost flood fills and region labels, until none were left for the finders
 * further down.  But a finder is concentric squares, so every line through
 * its centre shows the same ratio, and data rarely does that four times.  The
 * runs are judged against their span of seven modules, which a fattened
 * binarization leaves alone, and loosely: a finder two pixels to the module
 * quantizes badly.
 *
 * The acceptance bounds 14*run[2] >= 4*span and 28*run[k] <= 8*span imply
 * run[k] <= (8/28)*(14/4)*run[2] == run[2] for every k != 2, so outer runs
 * never need to scan past run[2] + 1 and can reject immediately on 0 or
 * > run[2], avoiding long vertical/diagonal walks across PSRAM.
 *
 * A line that fails only because a ring or gap run came out too short is
 * reported as CROSS_SHORT: that is what a single noise pixel does to it. */
enum cross_result { CROSS_OK, CROSS_SHORT, CROSS_FAIL };

static enum cross_result finder_cross_section(const struct k_quirc *q, int x,
                                              int y, int dx, int dy, int *mid,
                                              int *stone_len) {
  int run[5]; /* ring, gap, stone, gap, ring */
  int back = line_run_bounded(q, x, y, -dx, -dy, true, INT_MAX);
  int fwd = line_run_bounded(q, x, y, dx, dy, true, INT_MAX);
  int bx = x - back * dx, by = y - back * dy;
  int fx = x + fwd * dx, fy = y + fwd * dy;

  int r2 = back + fwd + 1;
  int lim = r2 + 1;
  run[2] = r2;

  run[1] = line_run_bounded(q, bx, by, -dx, -dy, false, lim);
  if (run[1] == 0 || run[1] > r2)
    return CROSS_FAIL;
  run[3] = line_run_bounded(q, fx, fy, dx, dy, false, lim);
  if (run[3] == 0 || run[3] > r2)
    return CROSS_FAIL;
  run[0] = line_run_bounded(q, bx - run[1] * dx, by - run[1] * dy, -dx, -dy,
                            true, lim);
  if (run[0] == 0 || run[0] > r2)
    return CROSS_FAIL;
  run[4] = line_run_bounded(q, fx + run[3] * dx, fy + run[3] * dy, dx, dy, true,
                            lim);
  if (run[4] == 0 || run[4] > r2)
    return CROSS_FAIL;

  *mid = (fwd - back) / 2;
  if (stone_len)
    *stone_len = r2;

  /* A gap or ring of 1/4 to 2 modules, a stone of 2 to 4.5.  Check short runs
   * before the upper stone bound: a noise pixel cutting a ring or gap also
   * shrinks `span`, which can push 14 * r2 past 9 * span even though the stone
   * itself is fine. */
  int span = run[0] + run[1] + run[2] + run[3] + run[4];
  if (14 * r2 < 4 * span)
    return CROSS_FAIL;
  int max8 = 8 * span;
  if (28 * run[0] > max8 || 28 * run[1] > max8 || 28 * run[3] > max8 ||
      28 * run[4] > max8)
    return CROSS_FAIL;
  if (28 * run[0] < span || 28 * run[1] < span || 28 * run[3] < span ||
      28 * run[4] < span)
    return CROSS_SHORT;
  if (14 * r2 > 9 * span)
    return CROSS_FAIL;
  return CROSS_OK;
}

/* finder_cross_section(), and if a run came out too short, the same line once
 * on either side, a quarter of the stone `stone` away (an eighth in each axis
 * on diagonals, where stepping in both x and y shrinks an axis-aligned
 * stone's chord by 2 * shift and would push a 45-degree stone onto its gap).
 * A noise pixel in a ring or gap cuts one line through a finder, rarely three;
 * a dense data pattern that fails the ratio is turned away at once, so clean
 * frames pay nothing.  `mid` is along the line, so it holds for the original
 * point too. */
static bool finder_cross_near(const struct k_quirc *q, int x, int y, int dx,
                              int dy, int stone, int *mid, int *stone_len) {
  enum cross_result r = finder_cross_section(q, x, y, dx, dy, mid, stone_len);
  if (r != CROSS_SHORT)
    return r == CROSS_OK;

  int shift = (dx && dy) ? stone / 8 : stone / 4;
  if (shift < 1)
    shift = 1;
  for (int side = -1; side <= 1; side += 2) {
    int sx = x - side * shift * dy, sy = y + side * shift * dx;
    if (sx < 0 || sy < 0 || sx >= q->w || sy >= q->h ||
        q->pixels[sy * q->w + sx] == QUIRC_PIXEL_WHITE)
      continue;
    if (finder_cross_section(q, sx, sy, dx, dy, mid, stone_len) == CROSS_OK)
      return true;
  }
  return false;
}

/* The column through a candidate's stone finds the finder's middle row, that
 * row its centre, and the diagonals through the centre confirm it.  `stone_w`
 * is the stone's width on the candidate row. */
static bool finder_cross_check(const struct k_quirc *q, int x, int y,
                               int stone_w, int *v_stone, int *h_stone) {
  int mid;

  if (!finder_cross_near(q, x, y, 0, 1, stone_w, &mid, v_stone))
    return false;
  y += mid;
  if (!finder_cross_near(q, x, y, 1, 0, *v_stone, &mid, h_stone))
    return false;
  x += mid;
  return finder_cross_near(q, x, y, 1, 1, *h_stone, &mid, NULL) &&
         finder_cross_near(q, x, y, 1, -1, *h_stone, &mid, NULL);
}

/* Kept out-of-line so finder_scan() stays small, register-resident, and free
 * of the stack canary and callee-saved spills required by record_capstone(). */
__attribute__((noinline)) static void test_capstone(struct k_quirc *q, int x,
                                                    int y, const int *pb) {
  int ring_right_x = x - pb[4];
  int ring_left_x = x - pb[4] - pb[3] - pb[2] - pb[1] - pb[0];
  int stone_x = x - pb[4] - pb[3] - pb[2];

  /* Every row through a finder is a candidate; all but the first find it
   * already recorded (or previously overflowed/capped with count == 0). */
  int seen = q->pixels[y * q->w + stone_x];
  if (seen >= QUIRC_PIXEL_REGION &&
      (q->regions[seen].capstone >= 0 || q->regions[seen].count == 0))
    return;

  int v_stone = 0, h_stone = 0;
  if (!finder_cross_check(q, stone_x + pb[2] / 2, y, pb[2], &v_stone, &h_stone))
    return;

  /* Flood the inner stone first: a real finder's stone is an isolated 3x3
   * module square, whereas a false positive's outer ring is often bridged into
   * the entire QR data matrix or dark background.  Once the stone's area is
   * known, the ratio test (stone*100 / ring >= 5) fixes an exact upper bound
   * of 20 * stone->count on any acceptable ring. */
  int64_t stone_cap64 = (int64_t)h_stone * (int64_t)v_stone * 8 + 64;
  int stone_cap = stone_cap64 > INT_MAX ? INT_MAX : (int)stone_cap64;
  int stone = region_code_capped(q, stone_x, y, stone_cap);
  if (stone < 0)
    return;

  struct quirc_region *stone_reg = &q->regions[stone];
  if (stone_reg->capstone >= 0)
    return;

  /* If the stone already reached either ring pixel, they are the same region */
  if (q->pixels[y * q->w + ring_right_x] == stone ||
      q->pixels[y * q->w + ring_left_x] == stone)
    return;

  int ring_cap =
      stone_reg->count > INT_MAX / 20 ? INT_MAX : stone_reg->count * 20;
  int ring_right = region_code_capped(q, ring_right_x, y, ring_cap);
  if (ring_right < 0 || ring_right == stone)
    return;

  int ring_left = region_code_capped(q, ring_left_x, y, ring_cap);
  if (ring_left != ring_right)
    return;

  struct quirc_region *ring_reg = &q->regions[ring_left];

  if (ring_reg->capstone >= 0)
    return;

  if (ring_reg->count <= 0)
    return;

  int ratio = stone_reg->count * 100 / ring_reg->count;
  if (ratio < 5 || ratio > 80)
    return;

  record_capstone(q, ring_left, stone);
}

HOT_FUNC
static void finder_scan(struct k_quirc *q, int y) {
  const quirc_pixel_t *row = q->pixels + y * q->w;
  int w = q->w;
  if (w <= 0)
    return;

  uint32_t cur_dark = row[0] != QUIRC_PIXEL_WHITE;
  uint32_t solid = cur_dark ? 0x01010101u : 0u;
  int start = 0;
  int run_count = 0;
  int r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0;
  int x = 0;

#define EMIT_ROW_TRANSITION(pos, next_dark)                                    \
  do {                                                                         \
    r0 = r1;                                                                   \
    r1 = r2;                                                                   \
    r2 = r3;                                                                   \
    r3 = r4;                                                                   \
    r4 = (pos) - start;                                                        \
    run_count++;                                                               \
    if (!(next_dark) && run_count >= 5 &&                                      \
        UNLIKELY(finder_ratio_match(r0, r1, r2, r3, r4))) {                    \
      int pb[5] = {r0, r1, r2, r3, r4};                                        \
      test_capstone(q, (pos), y, pb);                                          \
    }                                                                          \
    cur_dark = (next_dark);                                                    \
    solid ^= 0x01010101u;                                                      \
    start = (pos);                                                             \
  } while (0)

  if (K_QUIRC_LE_WORD_SCAN && sizeof(quirc_pixel_t) == 1) {
    for (; x < w && ((uintptr_t)(row + x) & 3); x++) {
      uint32_t d = row[x] != QUIRC_PIXEL_WHITE;
      if (d != cur_dark)
        EMIT_ROW_TRANSITION(x, d);
    }

    for (; x + 4 <= w; x += 4) {
      uint32_t v;
      memcpy(&v, row + x, 4);
      if (v == solid)
        continue;
      if (v == (solid ^ 0x01010101u)) {
        EMIT_ROW_TRANSITION(x, cur_dark ^ 1u);
        continue;
      }

      uint32_t d0 = (v & 0xffu) != 0;
      if (d0 != cur_dark)
        EMIT_ROW_TRANSITION(x, d0);
      uint32_t d1 = ((v >> 8) & 0xffu) != 0;
      if (d1 != cur_dark)
        EMIT_ROW_TRANSITION(x + 1, d1);
      uint32_t d2 = ((v >> 16) & 0xffu) != 0;
      if (d2 != cur_dark)
        EMIT_ROW_TRANSITION(x + 2, d2);
      uint32_t d3 = (v >> 24) != 0;
      if (d3 != cur_dark)
        EMIT_ROW_TRANSITION(x + 3, d3);
    }
  }

  for (; x < w; x++) {
    uint32_t d = row[x] != QUIRC_PIXEL_WHITE;
    if (d != cur_dark)
      EMIT_ROW_TRANSITION(x, d);
  }

#undef EMIT_ROW_TRANSITION
}

/* Cells of the 5x5 alignment pattern that disagree with the image around a
 * centre (px, py) in 16.16, using precomputed 16.16 cell offsets (ox, oy)
 * ordered with centre dark first, then alternating inner white and outer dark
 * cells so solid-light (bleed) and solid-dark areas abort early. */
ALWAYS_INLINE int alignment_pattern_errors_limited(const struct k_quirc *q,
                                                   int px, int py,
                                                   const int ox[25],
                                                   const int oy[25], int rx,
                                                   int ry, int limit) {
  const quirc_pixel_t *pixels = q->pixels;
  const unsigned w = (unsigned)q->w;
  const unsigned h = (unsigned)q->h;
  static const uint8_t want_dark[25] = {1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1,
                                        0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  int errors = 0;
  int cx = px >> 16;
  int cy = py >> 16;

  if (LIKELY(cx >= rx && cx < (int)w - rx && cy >= ry && cy < (int)h - ry)) {
    for (int k = 0; k < 25; k++) {
      unsigned x = (unsigned)((px + ox[k]) >> 16);
      unsigned y = (unsigned)((py + oy[k]) >> 16);
      if ((pixels[y * w + x] != QUIRC_PIXEL_WHITE) != want_dark[k]) {
        if (++errors > limit)
          return errors;
      }
    }
  } else {
    for (int k = 0; k < 25; k++) {
      unsigned x = (unsigned)((px + ox[k]) >> 16);
      unsigned y = (unsigned)((py + oy[k]) >> 16);
      int is_dark = (x < w && y < h && pixels[y * w + x] != QUIRC_PIXEL_WHITE);
      if (is_dark != want_dark[k]) {
        if (++errors > limit)
          return errors;
      }
    }
  }

  return errors;
}

/* Half a module along a finder edge's direction at the corner without a
 * finder, 16.16.  Each finder measures the pitch where it stands, seven
 * modules to `edge`; across a plane in perspective it is the pitch's
 * reciprocal that varies linearly, so the fourth corner's is the two adjacent
 * finders' less the opposite one's. */
static bool far_corner_half_module(const struct k_quirc *q,
                                   const struct quirc_grid *qr, int edge,
                                   int *hx, int *hy) {
  float inv_len = 0.0f;
  float dx = 0.0f;
  float dy = 0.0f;

  for (int i = 0; i < 3; i++) {
    const struct quirc_point *c = q->capstones[qr->caps[i]].corners;
    float ex = (float)(c[edge].x - c[0].x);
    float ey = (float)(c[edge].y - c[0].y);
    float len = sqrtf(ex * ex + ey * ey);
    float sign = (i == 1) ? -1.0f : 1.0f;

    if (len < 1.0f)
      return false;
    inv_len += sign / len;
    dx += sign * ex / len;
    dy += sign * ey / len;
  }

  /* Near-parallel finder edges extrapolate to anything at all; no symbol's
   * seven modules outgrow the image */
  float norm = sqrtf(dx * dx + dy * dy);
  int dim = q->w > q->h ? q->w : q->h;
  if (inv_len * (float)dim < 1.0f || norm < 0.5f)
    return false;

  float k = 65536.0f / (14.0f * inv_len * norm);
  *hx = (int)(dx * k);
  *hy = (int)(dy * k);
  return true;
}

/* Of 25 cells.  Data mistaken for the pattern scores around 12. */
#define ALIGNMENT_PATTERN_MAX_ERRORS 3
/* For a pattern whose black rings bleed has thinned, see record_qr_grid() */
#define ALIGNMENT_BLEED_MAX_ERRORS 4

/*
 * Locate the alignment pattern nearest the corner without a finder, the
 * fourth point the perspective hangs from, by its rings.
 *
 * Its centre is one dark module, and so is much of a dense code's data, while
 * the estimate to start from extends the finders' edges across the whole
 * symbol and lands a module or two out on a large one: the first region of a
 * module's size found near it is data about as often as not, and an anchor
 * that far out costs the read.  So slide the pattern over the neighbourhood in
 * half modules, and take the best match nearest the estimate.
 */
static bool find_alignment_within(struct k_quirc *q, int index, int max_errors,
                                  bool label_region, int ux, int uy, int vx,
                                  int vy) {
  struct quirc_grid *qr = &q->grids[index];

  if (qr->align.x < 0 || qr->align.y < 0 || qr->align.x >= q->w ||
      qr->align.y >= q->h)
    return false;

  int x0 = qr->align.x * 65536 + 32768;
  int y0 = qr->align.y * 65536 + 32768;
  int reach = qr->grid_size / 10;
  int best = max_errors + 1;
  int best_i = 0, best_j = 0, best_d = 0;

  if (reach < 6)
    reach = 6;
  const int ux2 = 2 * ux, uy2 = 2 * uy, vx2 = 2 * vx, vy2 = 2 * vy;

  /* Centre dark cell, then alternating inner-white / outer-dark pairs, then
   * the remaining outer-dark cells; matches want_dark[] above. */
  static const int8_t pts[25][2] = {
      {0, 0},  {-1, -1}, {-2, -2}, {0, -1},  {0, -2}, {1, -1},  {2, -2},
      {-1, 0}, {-2, 0},  {1, 0},   {2, 0},   {-1, 1}, {-2, 2},  {0, 1},
      {0, 2},  {1, 1},   {2, 2},   {-1, -2}, {1, -2}, {-2, -1}, {2, -1},
      {-2, 1}, {2, 1},   {-1, 2},  {1, 2},
  };
  int ox[25], oy[25];
  for (int k = 0; k < 25; k++) {
    ox[k] = pts[k][0] * ux2 + pts[k][1] * vx2;
    oy[k] = pts[k][0] * uy2 + pts[k][1] * vy2;
  }
  int rx = ((2 * (abs(ux2) + abs(vx2))) >> 16) + 2;
  int ry = ((2 * (abs(uy2) + abs(vy2))) >> 16) + 2;

  /* Expand in concentric rings from (0, 0) so `best` drops early (usually to
   * 0), letting later positions abort on their first mismatching cell. */
  for (int rad = 0; rad <= reach; rad++) {
    if (best == 0 && rad * rad >= best_d)
      break;
    for (int j = -rad; j <= rad; j++) {
      int i_step = (j == -rad || j == rad) ? 1 : (2 * rad);
      for (int i = -rad; i <= rad; i += i_step) {
        int d = i * i + j * j;
        int limit =
            (best > max_errors) ? max_errors : (d < best_d ? best : best - 1);
        if (limit < 0)
          continue;
        int errors = alignment_pattern_errors_limited(q, x0 + i * ux + j * vx,
                                                      y0 + i * uy + j * vy, ox,
                                                      oy, rx, ry, limit);
        if (errors < best || (errors == best && d < best_d)) {
          best = errors;
          best_i = i;
          best_j = j;
          best_d = d;
        }
      }
    }
  }
  if (best > max_errors)
    return false;

  /* The pattern matches over a small plateau around its centre, which is
   * the mean of the positions next to the winner that do as well */
  int n = 0, sum_i = 0, sum_j = 0;
  for (int j = best_j - 1; j <= best_j + 1; j++) {
    for (int i = best_i - 1; i <= best_i + 1; i++) {
      if (alignment_pattern_errors_limited(q, x0 + i * ux + j * vx,
                                           y0 + i * uy + j * vy, ox, oy, rx, ry,
                                           best) != best)
        continue;
      sum_i += i;
      sum_j += j;
      n++;
    }
  }
  qr->align.x = (x0 + (sum_i * ux + sum_j * vx) / n) >> 16;
  qr->align.y = (y0 + (sum_i * uy + sum_j * vy) / n) >> 16;

  if (label_region) {
    /* The centre module's own centre of mass is finer still, where it stands
     * alone as it should.  The products outgrow an int on the largest images.
     * Cap the flood fill at the acceptance bound so a bridged centre does not
     * flood the surrounding data matrix. */
    int64_t cross =
        (int64_t)(ux >> 7) * (vy >> 7) - (int64_t)(uy >> 7) * (vx >> 7);
    int64_t module_area = (cross < 0 ? -cross : cross) >> 16;
    int64_t max_area64 = 3 * module_area;
    int max_area = max_area64 > INT_MAX ? INT_MAX : (int)max_area64;
    if (max_area > 0) {
      int code = region_code_capped(q, qr->align.x, qr->align.y, max_area);
      if (code >= 0 && q->regions[code].count <= max_area)
        qr->align_region = code;
    }
  }
  return true;
}

static inline bool find_alignment_pattern(struct k_quirc *q, int index) {
  int ux, uy, vx, vy;
  if (!far_corner_half_module(q, &q->grids[index], 1, &ux, &uy) ||
      !far_corner_half_module(q, &q->grids[index], 3, &vx, &vy))
    return false;
  return find_alignment_within(q, index, ALIGNMENT_PATTERN_MAX_ERRORS, true, ux,
                               uy, vx, vy);
}

/*
 * Grid fitness: how well a code's known structure matches the image under a
 * candidate perspective, every cell sampled at its centre and at four corners
 * a fifth of a module out.
 *
 * Fitting evaluates a few hundred thousand cells and floating point is the
 * whole cost, so cell centres are walked along lines, where the map's
 * numerators and denominator advance by additions, and the samples around a
 * centre are integer steps along the map's Jacobian, taken once per pattern.
 */

/* Image-space steps, 16.16, for a fifth of a module along u and v, and how far
 * from a cell's centre its samples reach, in whole pixels. */
struct sample_steps {
  int xu, xv, yu, yv;
  int reach_x, reach_y;
};

static bool sample_steps_at(const float *c, float u, float v,
                            struct sample_steps *s) {
  float inv = 1.0f / (c[6] * u + c[7] * v + 1.0f);
  float px = (c[0] * u + c[1] * v + c[2]) * inv;
  float py = (c[3] * u + c[4] * v + c[5]) * inv;
  float k = inv * (0.2f * 65536.0f);
  float xu = (c[0] - c[6] * px) * k;
  float xv = (c[1] - c[7] * px) * k;
  float yu = (c[3] - c[6] * py) * k;
  float yv = (c[4] - c[7] * py) * k;

  /* A degenerate fit has no usable steps (NaN fails the test too) */
  if (!(fabsf(xu) + fabsf(xv) + fabsf(yu) + fabsf(yv) < 1e8f))
    return false;

  s->xu = (int)xu;
  s->xv = (int)xv;
  s->yu = (int)yu;
  s->yv = (int)yv;
  s->reach_x = ((abs(s->xu) + abs(s->xv)) >> 16) + 1;
  s->reach_y = ((abs(s->yu) + abs(s->yv)) >> 16) + 1;
  return true;
}

/* The perspective map at a cell centre, as numerators and denominator */
struct cell_cursor {
  const float *c;
  float nx, ny, den;
};

static void cursor_set(struct cell_cursor *k, const float *c, int x, int y) {
  float u = x + 0.5f;
  float v = y + 0.5f;
  k->c = c;
  k->nx = c[0] * u + c[1] * v + c[2];
  k->ny = c[3] * u + c[4] * v + c[5];
  k->den = c[6] * u + c[7] * v + 1.0f;
}

enum { DIR_U, DIR_V, DIR_BACK_U, DIR_BACK_V };

ALWAYS_INLINE int dark_at(const quirc_pixel_t *pixels, unsigned w, int fx,
                          int fy) {
  return pixels[(unsigned)(fy >> 16) * w + (unsigned)(fx >> 16)] != 0;
}

/* Score n cells from the cursor along dir, leaving it on the cell after the
 * last: +1 per dark sample, -1 per light; reversed on even cells if
 * `alternate`. */
HOT_FUNC
static int fitness_line(const struct k_quirc *q, const struct sample_steps *s,
                        struct cell_cursor *k, int dir, int n, bool alternate) {
  const quirc_pixel_t *pixels = q->pixels;
  const unsigned w = (unsigned)q->w;
  const unsigned h = (unsigned)q->h;
  const int xu = s->xu, xv = s->xv, yu = s->yu, yv = s->yv;
  const int xu2 = 2 * xu, yu2 = 2 * yu;
  const int xv2 = 2 * xv, yv2 = 2 * yv;
  const int xuv = xu + xv, yuv = yu + yv;
  const int xuv2 = 2 * xuv, yuv2 = 2 * yuv;
  const int reach_x = s->reach_x, reach_y = s->reach_y;
  const int max_cx = (int)w - 2 * reach_x - 1;
  const int max_cy = (int)h - 2 * reach_y - 1;
  const bool room_ok = (max_cx > 0) && (max_cy > 0);
  const float *c = k->c + (dir & 1);
  const bool back = dir & 2;
  const float nx_step = back ? -c[0] : c[0];
  const float ny_step = back ? -c[3] : c[3];
  const float den_step = back ? -c[6] : c[6];
  float nx = k->nx, ny = k->ny, den = k->den;
  float nx_s = nx * 65536.0f, ny_s = ny * 65536.0f;
  const float nx_step_s = nx_step * 65536.0f;
  const float ny_step_s = ny_step * 65536.0f;
  float inv = 1.0f / den;
  const float abs_den_step = fabsf(den_step);
  int score = 0;

  for (int i = 0; i < n; i++) {
    if (i > 0) {
      /* One Newton-Raphson step tracks 1/den accurately when den moves slowly;
       * fall back to a real divide near a vanishing denominator. */
      if (LIKELY(abs_den_step <= 0.05f * fabsf(den)))
        inv *= 2.0f - den * inv;
      else
        inv = 1.0f / den;
    }
    float px = nx_s * inv;
    float py = ny_s * inv;

    /* Cells far outside the image score nothing, and would overflow below */
    if (fabsf(px) + fabsf(py) < 8192.0f * 65536.0f) {
      int ipx = (int)px;
      int ipy = (int)py;
      int fx = ipx + 32768 - xuv; /* first sample; 32768 rounds */
      int fy = ipy + 32768 - yuv;
      unsigned cx = (unsigned)((ipx >> 16) - reach_x);
      unsigned cy = (unsigned)((ipy >> 16) - reach_y);
      int cell = 0;

      if (LIKELY(room_ok && cx < (unsigned)max_cx && cy < (unsigned)max_cy)) {
        cell = dark_at(pixels, w, fx, fy) +
               dark_at(pixels, w, fx + xu2, fy + yu2) +
               dark_at(pixels, w, fx + xuv, fy + yuv) +
               dark_at(pixels, w, fx + xv2, fy + yv2) +
               dark_at(pixels, w, fx + xuv2, fy + yuv2);
        cell = 2 * cell - 5;
      } else {
        for (int j = 0; j < 3; j++) {
          for (int m = j & 1; m < 3; m += 2) {
            unsigned sx = (unsigned)((fx + m * xu) >> 16);
            unsigned sy = (unsigned)((fy + m * yu) >> 16);
            if (sx < w && sy < h)
              cell += pixels[sy * w + sx] ? 1 : -1;
          }
          fx += xv;
          fy += yv;
        }
      }
      score += (alternate && !(i & 1)) ? -cell : cell;
    }

    nx_s += nx_step_s;
    ny_s += ny_step_s;
    den += den_step;
  }

  k->nx = nx + (float)n * nx_step;
  k->ny = ny + (float)n * ny_step;
  k->den = den;
  return score;
}

/* Concentric square rings around (cx, cy), dark or light as `ring_sign` gives
 * them from the centre out.  Walks the (2r+1)x(2r+1) patch row by row from a
 * single 1/den division at the top-left corner, tracking 1/den along both axes
 * with a Newton-Raphson step (falling back to a real divide near a vanishing
 * denominator). */
HOT_FUNC
static int fitness_rings(const struct k_quirc *q, const float *c, int cx,
                         int cy, const int8_t *ring_sign, int rings) {
  struct sample_steps s;

  if (!sample_steps_at(c, cx + 0.5f, cy + 0.5f, &s))
    return 0;

  const quirc_pixel_t *pixels = q->pixels;
  const unsigned w = (unsigned)q->w;
  const unsigned h = (unsigned)q->h;
  const int xu = s.xu, xv = s.xv, yu = s.yu, yv = s.yv;
  const int xu2 = 2 * xu, yu2 = 2 * yu;
  const int xv2 = 2 * xv, yv2 = 2 * yv;
  const int xuv = xu + xv, yuv = yu + yv;
  const int xuv2 = 2 * xuv, yuv2 = 2 * yuv;
  const int reach_x = s.reach_x, reach_y = s.reach_y;
  const int max_cx = (int)w - 2 * reach_x - 1;
  const int max_cy = (int)h - 2 * reach_y - 1;
  const bool room_ok = (max_cx > 0) && (max_cy > 0);

  const int rad = rings - 1;
  const int side = 2 * rad + 1;
  const float u0 = (float)(cx - rad) + 0.5f;
  const float v0 = (float)(cy - rad) + 0.5f;
  const float c0_s = c[0] * 65536.0f, c1_s = c[1] * 65536.0f;
  const float c3_s = c[3] * 65536.0f, c4_s = c[4] * 65536.0f;
  const float c6 = c[6], c7 = c[7];
  const float abs_c6 = fabsf(c6), abs_c7 = fabsf(c7);

  float row_nx = (c[0] * u0 + c[1] * v0 + c[2]) * 65536.0f;
  float row_ny = (c[3] * u0 + c[4] * v0 + c[5]) * 65536.0f;
  float row_den = c6 * u0 + c7 * v0 + 1.0f;
  float row_inv = 1.0f / row_den;
  int score = 0;

  for (int j = 0; j < side; j++) {
    if (j > 0) {
      if (LIKELY(abs_c7 <= 0.05f * fabsf(row_den)))
        row_inv *= 2.0f - row_den * row_inv;
      else
        row_inv = 1.0f / row_den;
    }
    int dy = abs(j - rad);
    float nx = row_nx, ny = row_ny, den = row_den, inv = row_inv;
    for (int i = 0; i < side; i++) {
      if (i > 0) {
        if (LIKELY(abs_c6 <= 0.05f * fabsf(den)))
          inv *= 2.0f - den * inv;
        else
          inv = 1.0f / den;
      }
      float px = nx * inv;
      float py = ny * inv;
      if (LIKELY(fabsf(px) + fabsf(py) < 8192.0f * 65536.0f)) {
        int ipx = (int)px;
        int ipy = (int)py;
        int fx = ipx + 32768 - xuv;
        int fy = ipy + 32768 - yuv;
        unsigned bx = (unsigned)((ipx >> 16) - reach_x);
        unsigned by = (unsigned)((ipy >> 16) - reach_y);
        int cell = 0;
        if (LIKELY(room_ok && bx < (unsigned)max_cx && by < (unsigned)max_cy)) {
          cell = dark_at(pixels, w, fx, fy) +
                 dark_at(pixels, w, fx + xu2, fy + yu2) +
                 dark_at(pixels, w, fx + xuv, fy + yuv) +
                 dark_at(pixels, w, fx + xv2, fy + yv2) +
                 dark_at(pixels, w, fx + xuv2, fy + yuv2);
          cell = 2 * cell - 5;
        } else {
          for (int sy = 0; sy < 3; sy++) {
            for (int sx = sy & 1; sx < 3; sx += 2) {
              unsigned px_i = (unsigned)((fx + sx * xu) >> 16);
              unsigned py_i = (unsigned)((fy + sx * yu) >> 16);
              if (px_i < w && py_i < h)
                cell += pixels[py_i * w + px_i] ? 1 : -1;
            }
            fx += xv;
            fy += yv;
          }
        }
        int dx = abs(i - rad);
        int ring = dx > dy ? dx : dy;
        score += ring_sign[ring] * cell;
      }
      nx += c0_s;
      ny += c3_s;
      den += c6;
    }
    row_nx += c1_s;
    row_ny += c4_s;
    row_den += c7;
  }
  return score;
}

static int fitness_apat(const struct k_quirc *q, const float *c, int cx,
                        int cy) {
  static const int8_t sign[] = {1, -1, 1};
  return fitness_rings(q, c, cx, cy, sign, 3);
}

static int fitness_capstone(const struct k_quirc *q, const float *c, int x,
                            int y) {
  static const int8_t sign[] = {1, 1, -1, 1};
  return fitness_rings(q, c, x + 3, y + 3, sign, 4);
}

/* A timing pattern: n alternating cells from (x, y) along dir, the sampling
 * steps refreshed every few cells. */
static int fitness_timing(const struct k_quirc *q, const float *c, int x, int y,
                          int dir, int n) {
  const int segment = 8; /* even: every segment starts on a light cell */
  struct cell_cursor k;
  int score = 0;

  cursor_set(&k, c, x, y);
  for (int i = 0; i < n; i += segment) {
    int len = (n - i < segment) ? n - i : segment;
    float mid = i + 0.5f * len;
    struct sample_steps s;
    if (!sample_steps_at(c, x + 0.5f + (dir == DIR_U ? mid : 0.0f),
                         y + 0.5f + (dir == DIR_V ? mid : 0.0f), &s))
      return score;
    score += fitness_line(q, &s, &k, dir, len, true);
  }
  return score;
}

static int fitness_total_cells(int gs, int version, int *out_ap_count,
                               int *out_stride) {
  int total = 2 * (gs - 14) + 3 * 49;
  int ap_count = 0;
  int stride = 1;

  if (version >= 0 && version <= QUIRC_MAX_VERSION) {
    const struct quirc_version_info *info = &quirc_version_db[version];
    while ((ap_count < QUIRC_MAX_ALIGNMENT) && info->apat[ap_count])
      ap_count++;
    if (ap_count >= 3)
      total += 2 * (ap_count - 2) * 25;
    stride = (ap_count >= 4) ? 2 : 1;
    if (ap_count >= 2) {
      int n = (ap_count - 2) / stride + 1;
      total += n * n * 25;
    }
  }
  *out_ap_count = ap_count;
  *out_stride = stride;
  return total;
}

/* Score all known patterns, returning early as soon as even a perfect +5 on
 * every remaining cell cannot beat `floor_score`.  Patterns farthest from the
 * origin are scored first so poor perspective adjustments fail fast. */
static int fitness_all(const struct k_quirc *q, int index, int floor_score) {
  const struct quirc_grid *qr = &q->grids[index];
  const float *c = qr->c;
  int gs = qr->grid_size;
  int version = (gs - 17) / 4;
  int ap_count, stride;
  int rem = fitness_total_cells(gs, version, &ap_count, &stride);
  int score = 0;

  if (ap_count >= 2) {
    const struct quirc_version_info *info = &quirc_version_db[version];
    /* Up to 36 inner patterns over-determine an eight-parameter map; every
     * other one will do, counted back from the far corner, whose pattern is
     * the only anchor there. */
    for (int i = ap_count - 1; i >= 1; i -= stride) {
      for (int j = ap_count - 1; j >= 1; j -= stride) {
        score += fitness_apat(q, c, info->apat[i], info->apat[j]);
        rem -= 25;
        if (score + 5 * rem <= floor_score)
          return INT_MIN;
      }
    }

    for (int i = 1; i + 1 < ap_count; i++) {
      score += fitness_apat(q, c, 6, info->apat[i]);
      rem -= 25;
      if (score + 5 * rem <= floor_score)
        return INT_MIN;
      score += fitness_apat(q, c, info->apat[i], 6);
      rem -= 25;
      if (score + 5 * rem <= floor_score)
        return INT_MIN;
    }
  }

  score += fitness_capstone(q, c, gs - 7, 0);
  rem -= 49;
  if (score + 5 * rem <= floor_score)
    return INT_MIN;

  score += fitness_capstone(q, c, 0, gs - 7);
  rem -= 49;
  if (score + 5 * rem <= floor_score)
    return INT_MIN;

  int tlen = gs - 14;
  score += fitness_timing(q, c, 7, 6, DIR_U, tlen);
  rem -= tlen;
  if (score + 5 * rem <= floor_score)
    return INT_MIN;

  score += fitness_timing(q, c, 6, 7, DIR_V, tlen);
  rem -= tlen;
  if (score + 5 * rem <= floor_score)
    return INT_MIN;

  score += fitness_capstone(q, c, 0, 0);
  return score;
}

#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
static int clamp_threshold_offset(int offset) {
  if (offset > K_QUIRC_THRESHOLD_OFFSET_MAX)
    return K_QUIRC_THRESHOLD_OFFSET_MAX;
  if (offset < -K_QUIRC_THRESHOLD_OFFSET_MAX)
    return -K_QUIRC_THRESHOLD_OFFSET_MAX;
  return offset;
}

/*
 * Close the loop on the finder areas gathered this frame.  The correction is
 * proportional to the measured error, so the operating point is reached in a
 * frame or two rather than one gray level at a time -- on an animated QR the
 * frames spent travelling are payload parts missed.
 */
static void update_threshold_offset(struct k_quirc *q) {
  uint32_t ring = q->dilation_ring;
  uint32_t white = q->dilation_white;

  float den = 4.0f * (float)ring + 6.0f * (float)white;
  if (den <= 0.0f) {
    /* Nothing to measure: leak one level towards the default.  Finder
     * detection itself fails at the extremes of the range, so an offset that
     * suited one scene can leave the loop unable to see the next; leaking
     * walks it back until measurement resumes.  At one level per frame a
     * subject that briefly left the frame loses almost nothing. */
    if (q->threshold_offset > default_threshold_offset)
      q->threshold_offset--;
    else if (q->threshold_offset < default_threshold_offset)
      q->threshold_offset++;
    return;
  }

  /* Steer the measured dilation to zero: the finders then measure the size
   * they are specified to be.  There is no fitted set point here. */
  float correction =
      -K_QUIRC_DILATION_GAIN * (2.0f * (float)ring - 3.0f * (float)white) / den;

  int step = (int)(correction + (correction >= 0.0f ? 0.5f : -0.5f));
  if (step > -K_QUIRC_THRESHOLD_STEP_MIN && step < K_QUIRC_THRESHOLD_STEP_MIN)
    return; /* inside the deadband: already at the operating point */
  if (step > K_QUIRC_THRESHOLD_STEP_MAX)
    step = K_QUIRC_THRESHOLD_STEP_MAX;
  else if (step < -K_QUIRC_THRESHOLD_STEP_MAX)
    step = -K_QUIRC_THRESHOLD_STEP_MAX;

  q->threshold_offset = clamp_threshold_offset(q->threshold_offset + step);
}

int k_quirc_get_threshold_offset(void) { return default_threshold_offset; }
void k_quirc_set_threshold_offset(int offset) {
  default_threshold_offset = clamp_threshold_offset(offset);
}
int k_quirc_get_threshold_offset_for(const struct k_quirc *q) {
  return q ? q->threshold_offset : default_threshold_offset;
}
void k_quirc_set_threshold_offset_for(struct k_quirc *q, int offset) {
  if (q)
    q->threshold_offset = clamp_threshold_offset(offset);
}
#else
int k_quirc_get_threshold_offset(void) { return 0; }
void k_quirc_set_threshold_offset(int offset) { (void)offset; }
int k_quirc_get_threshold_offset_for(const struct k_quirc *q) {
  (void)q;
  return 0;
}
void k_quirc_set_threshold_offset_for(struct k_quirc *q, int offset) {
  (void)q;
  (void)offset;
}
#endif

#define JIGGLE_PASSES 2

static void jiggle_perspective(struct k_quirc *q, int index) {
  struct quirc_grid *qr = &q->grids[index];
  int ap_count, stride;
  int max_score =
      5 * fitness_total_cells(qr->grid_size, (qr->grid_size - 17) / 4,
                              &ap_count, &stride);
  int best = fitness_all(q, index, INT_MIN);
  if (best >= max_score)
    return;

  float adjustments[8];

  float step_factor = 0.42f / (float)qr->grid_size;
  for (int i = 0; i < 8; i++)
    adjustments[i] = qr->c[i] * step_factor;

  for (int pass = 0; pass < JIGGLE_PASSES; pass++) {
    for (int i = 0; i < 16; i++) {
      int j = i >> 1;
      float old = qr->c[j];
      float step = adjustments[j];
      float new_val = (i & 1) ? old + step : old - step;

      if (new_val == old)
        continue; /* a zero coefficient: the same map again */
      qr->c[j] = new_val;
      int test = fitness_all(q, index, best);

      if (test > best) {
        best = test;
        if (best >= max_score)
          return;
        i |= 1; /* stepping back up from here is the value just beaten */
      } else {
        qr->c[j] = old;
      }
    }

    for (int i = 0; i < 8; i++)
      adjustments[i] *= 0.5f;
  }
}

static int setup_qr_perspective(struct k_quirc *q, int index) {
  struct quirc_grid *qr = &q->grids[index];
  float gs = (float)qr->grid_size;

  struct quirc_point *c0 = &q->capstones[qr->caps[0]].center;
  struct quirc_point *c1 = &q->capstones[qr->caps[1]].center;
  struct quirc_point *c2 = &q->capstones[qr->caps[2]].center;

  float img[4][2] = {{(float)c1->x, (float)c1->y},
                     {(float)c2->x, (float)c2->y},
                     {(float)qr->align.x, (float)qr->align.y},
                     {(float)c0->x, (float)c0->y}};

  float mod[4][2] = {{3.5f, 3.5f},
                     {gs - 3.5f, 3.5f},
                     {gs - 6.5f, gs - 6.5f},
                     {3.5f, gs - 3.5f}};

  if (qr->grid_size == 21) {
    mod[2][0] = gs - 7.0f;
    mod[2][1] = gs - 7.0f;
  }

  if (!perspective_setup_direct(qr->c, img, mod))
    return 0;

  jiggle_perspective(q, index);
  return 1;
}

/* Closed-form affine map through the three finder centres for grid size `gs`,
 * immune to bleed thinning the finder edges and needing no 8x8 solve. */
static void affine_perspective(const struct k_quirc *q,
                               const struct quirc_grid *qr, int gs,
                               float c[QUIRC_PERSPECTIVE_PARAMS]) {
  const struct quirc_point *c0 = &q->capstones[qr->caps[0]].center;
  const struct quirc_point *c1 = &q->capstones[qr->caps[1]].center;
  const struct quirc_point *c2 = &q->capstones[qr->caps[2]].center;
  float inv_s = 1.0f / (float)(gs - 7);
  c[0] = (float)(c2->x - c1->x) * inv_s;
  c[1] = (float)(c0->x - c1->x) * inv_s;
  c[2] = (float)c1->x - 3.5f * (c[0] + c[1]);
  c[3] = (float)(c2->y - c1->y) * inv_s;
  c[4] = (float)(c0->y - c1->y) * inv_s;
  c[5] = (float)c1->y - 3.5f * (c[3] + c[4]);
  c[6] = 0.0f;
  c[7] = 0.0f;
}

/* How well the timing rows and finders fit, from -1 to 1.  They lie along
 * the edges between the finder centres, so they hardly depend on where the
 * alignment pattern is, and a grid one version off puts every timing cell
 * past the first few out of step. */
static float timing_fit(const struct k_quirc *q, const struct quirc_grid *qr) {
  const float *c = qr->c;
  int gs = qr->grid_size;
  int score = fitness_timing(q, c, 7, 6, DIR_U, gs - 14) +
              fitness_timing(q, c, 6, 7, DIR_V, gs - 14) +
              fitness_capstone(q, c, 0, 0) + fitness_capstone(q, c, gs - 7, 0) +
              fitness_capstone(q, c, 0, gs - 7);
  /* five samples a cell, each +-1 */
  return (float)score / (float)(5 * (2 * (gs - 14) + 3 * 49));
}

/* The alignment pattern's centre by an affine map through the finder
 * centres, which bleed leaves in place, unlike the finder edges. */
static void affine_alignment(const struct k_quirc *q, struct quirc_grid *qr) {
  const struct quirc_point *c0 = &q->capstones[qr->caps[0]].center;
  const struct quirc_point *c1 = &q->capstones[qr->caps[1]].center;
  const struct quirc_point *c2 = &q->capstones[qr->caps[2]].center;
  float f = (qr->grid_size - 10.0f) / (qr->grid_size - 7.0f);
  qr->align.x = (int)(c1->x + f * (c2->x - c1->x) + f * (c0->x - c1->x) + 0.5f);
  qr->align.y = (int)(c1->y + f * (c2->y - c1->y) + f * (c0->y - c1->y) + 0.5f);
}

/* Better timing fit a neighbouring size needs before it replaces the
 * estimate, so that a near-tie keeps it.  A frame that fits no size can
 * still clear the margin by chance; in testing those did not decode at the
 * estimate either. */
#define GRID_SIZE_MARGIN 0.05f

/* Fallback when neither the corner-based nor centre-based version block read
 * confirmed the size: try the estimate and two versions either side under the
 * closed-form affine map through the finder centres and keep the size whose
 * timing rows fit clearly best, before the alignment search runs. */
static void check_grid_size(struct k_quirc *q, int index) {
  static const int deltas[] = {0, -4, 4, -8, 8};
  struct quirc_grid *qr = &q->grids[index];
  int estimate = qr->grid_size;
  int best_size = estimate;
  float base = -2.0f, best = -2.0f;

  for (size_t n = 0; n < sizeof(deltas) / sizeof(deltas[0]); n++) {
    int gs = estimate + deltas[n];
    if (gs < 25 || gs > 4 * QUIRC_MAX_VERSION + 17)
      continue;
    qr->grid_size = gs;
    affine_perspective(q, qr, gs, qr->c);
    float fit = timing_fit(q, qr);
    if (!deltas[n]) {
      base = fit;
      if (base >= 1.0f - GRID_SIZE_MARGIN)
        break;
    }
    if (fit > best) {
      best = fit;
      best_size = gs;
    }
  }

  qr->grid_size = (best_size != estimate && best > base + GRID_SIZE_MARGIN)
                      ? best_size
                      : estimate;
}

static float length(struct quirc_point a, struct quirc_point b) {
  float dx = (float)(abs(a.x - b.x) + 1);
  float dy = (float)(abs(a.y - b.y) + 1);
  return sqrtf(dx * dx + dy * dy);
}

/*
 * From version 7 up a code states its version: six bits and twelve of BCH
 * parity, in a 3x6 block left of the top-right finder and again above the
 * bottom-left one.  Both are read through the finder's own perspective, where
 * the block is cells -4..-2 by 0..5.
 */
static uint32_t version_codeword(int version) {
  uint32_t rem = (uint32_t)version << 12;
  for (int i = 17; i >= 12; i--)
    if (rem & (1u << i))
      rem ^= 0x1f25u << (i - 12);
  return ((uint32_t)version << 12) | rem;
}

static uint32_t read_version_block(const struct k_quirc *q,
                                   const struct quirc_capstone *cap,
                                   bool left_of) {
  struct sample_steps s;
  uint32_t word = 0;

  if (!sample_steps_at(cap->c, left_of ? -2.5f : 3.0f, left_of ? 3.0f : -2.5f,
                       &s))
    return 0;

  for (int bit = 0; bit < 18; bit++) {
    int across = bit % 3 - 4;
    int along = bit / 3;
    struct cell_cursor k;
    cursor_set(&k, cap->c, left_of ? across : along, left_of ? along : across);
    if (fitness_line(q, &s, &k, DIR_U, 1, false) > 0)
      word |= 1u << bit;
  }
  return word;
}

static uint32_t
read_version_block_affine(const struct k_quirc *q,
                          const float ac[QUIRC_PERSPECTIVE_PARAMS], int gs,
                          bool left_of) {
  struct sample_steps s;
  uint32_t word = 0;

  if (!sample_steps_at(ac, 0.0f, 0.0f, &s))
    return 0;

  for (int bit = 0; bit < 18; bit++) {
    int across = bit % 3 - 4;
    int along = bit / 3;
    struct cell_cursor k;
    cursor_set(&k, ac, left_of ? (gs - 7) + across : along,
               left_of ? along : (gs - 7) + across);
    if (fitness_line(q, &s, &k, DIR_U, 1, false) > 0)
      word |= 1u << bit;
  }
  return word;
}

static int bit_errors(uint32_t word, int version) {
  int errors = 0;
  for (uint32_t x = word ^ version_codeword(version); x; x &= x - 1)
    errors++;
  return errors;
}

enum version_confirm {
  VERSION_UNCONFIRMED = 0,
  VERSION_BY_CENTRES = 1,
  VERSION_BY_CORNERS = 2,
};

/* The stated version, if one within two of the estimate reads with the three
 * bit errors the parity corrects; else the estimate.  Below version 7 there
 * is only data where the block would be, and one random word in seventy
 * passes, so while the estimate leaves that open both copies must agree, or
 * one be exact.
 *
 * When bleed thins the finder rings, cap->c is mis-scaled and extrapolates
 * the version blocks into the adjacent column.  If the corner-based read
 * confirms nothing, sample once more through the finder centres, which bleed
 * leaves in place; `confirmed` keeps the two apart so record_qr_grid() still
 * knows whether the finder corners can be trusted for alignment. */
static int stated_version(const struct k_quirc *q, const struct quirc_grid *qr,
                          int estimate, enum version_confirm *confirmed) {
  *confirmed = VERSION_UNCONFIRMED;
  if (estimate < 5)
    return estimate;

  uint32_t top_right = read_version_block(q, &q->capstones[qr->caps[2]], true);
  uint32_t bottom_left =
      read_version_block(q, &q->capstones[qr->caps[0]], false);
  int best = estimate;
  int best_errors = 4;
  int best_sum = INT_MAX;

  for (int v = estimate - 2; v <= estimate + 2; v++) {
    if (v < 7 || v > QUIRC_MAX_VERSION)
      continue;
    int e0 = bit_errors(top_right, v);
    int e1 = bit_errors(bottom_left, v);
    bool fits = (estimate >= 7) ? (e0 <= 3 || e1 <= 3)
                                : ((e0 <= 3 && e1 <= 3) || !e0 || !e1);
    int errors = (e0 < e1) ? e0 : e1;
    int sum = e0 + e1;
    if (fits &&
        (errors < best_errors || (errors == best_errors && sum < best_sum))) {
      best_errors = errors;
      best_sum = sum;
      best = v;
    }
  }
  if (best_errors <= 3) {
    *confirmed = VERSION_BY_CORNERS;
    return best;
  }

  static const int dv_order[5] = {0, -1, 1, -2, 2};
  for (int i = 0; i < 5; i++) {
    int v = estimate + dv_order[i];
    if (v < 7 || v > QUIRC_MAX_VERSION)
      continue;
    int gs = 4 * v + 17;
    float ac[QUIRC_PERSPECTIVE_PARAMS];
    affine_perspective(q, qr, gs, ac);
    uint32_t tr = read_version_block_affine(q, ac, gs, true);
    uint32_t bl = read_version_block_affine(q, ac, gs, false);
    int e0 = bit_errors(tr, v);
    int e1 = bit_errors(bl, v);
    bool fits = (estimate >= 7) ? (e0 <= 3 || e1 <= 3)
                                : ((e0 <= 3 && e1 <= 3) || !e0 || !e1);
    int errors = (e0 < e1) ? e0 : e1;
    int sum = e0 + e1;
    if (fits &&
        (errors < best_errors || (errors == best_errors && sum < best_sum))) {
      best_errors = errors;
      best_sum = sum;
      best = v;
      if (sum == 0)
        break;
    }
  }
  if (best_errors <= 3)
    *confirmed = VERSION_BY_CENTRES;
  return best;
}

/* Sets qr->grid_size, 0 if out of range.  Returns how a version block
 * confirmed the size (if at all). */
static enum version_confirm measure_grid_size(struct k_quirc *q, int index) {
  struct quirc_grid *qr = &q->grids[index];

  struct quirc_capstone *a = &(q->capstones[qr->caps[0]]);
  struct quirc_capstone *b = &(q->capstones[qr->caps[1]]);
  struct quirc_capstone *c = &(q->capstones[qr->caps[2]]);

  float ab = length(b->corners[0], a->corners[3]);
  float capstone_ab_size = (length(b->corners[0], b->corners[3]) +
                            length(a->corners[0], a->corners[3])) *
                           0.5f;
  float ver_grid = 7.0f * ab / capstone_ab_size;

  float bc = length(b->corners[0], c->corners[1]);
  float capstone_bc_size = (length(b->corners[0], b->corners[1]) +
                            length(c->corners[0], c->corners[1])) *
                           0.5f;
  float hor_grid = 7.0f * bc / capstone_bc_size;

  float grid_size_estimate = (ver_grid + hor_grid) * 0.5f;

  /* Finder size against finder spacing is good to a version or so: a pixel's
   * error in a corner is already a few percent. */
  int ver = (int)((grid_size_estimate - 15.0f) * 0.25f);
  enum version_confirm confirmed;
  ver = stated_version(q, qr, ver, &confirmed);
  if (ver > QUIRC_MAX_VERSION) {
    /* Reject rather than clamp. Clamping produced a QUIRC_MAX_VERSION grid for
     * a symbol that is physically larger, so sampling ran on the wrong lattice
     * and the code failed data ECC after a full Reed-Solomon pass - a silent
     * misread dressed up as a decode failure. Dropping the candidate here
     * reports nothing and skips that wasted work. Callers treat grid_size 0 as
     * "no grid" via the < 21 test in record_qr_grid(). */
    K_QUIRC_LOGD(TAG, "QR version %d exceeds supported maximum %d", ver,
                 QUIRC_MAX_VERSION);
    qr->grid_size = 0;
    return VERSION_UNCONFIRMED;
  }

  qr->grid_size = 4 * ver + 17;
  return confirmed;
}

static K_QUIRC_WARN_UNUSED_RESULT int
rotate_capstone(struct quirc_capstone *cap, const struct quirc_point *h0,
                const struct quirc_point *hd) {
  struct quirc_point copy[4];
  float c[QUIRC_PERSPECTIVE_PARAMS];
  int best = 0;
  int best_score = 0;

  for (int j = 0; j < 4; j++) {
    struct quirc_point *p = &cap->corners[j];
    int score = (p->x - h0->x) * -hd->y + (p->y - h0->y) * hd->x;

    if (!j || score < best_score) {
      best = j;
      best_score = score;
    }
  }

  for (int j = 0; j < 4; j++)
    memcpy(&copy[j], &cap->corners[(j + best) % 4], sizeof(copy[j]));
  if (!perspective_setup(c, copy, 7.0f, 7.0f))
    return 0;

  memcpy(cap->corners, copy, sizeof(cap->corners));
  memcpy(cap->c, c, sizeof(c));
  return 1;
}

static void record_qr_grid(struct k_quirc *q, int a, int b, int c) {
  struct quirc_point h0, hd;
  struct quirc_grid *qr;

  if (q->num_grids >= QUIRC_MAX_GRIDS)
    return;

  memcpy(&h0, &q->capstones[a].center, sizeof(h0));
  hd.x = q->capstones[c].center.x - q->capstones[a].center.x;
  hd.y = q->capstones[c].center.y - q->capstones[a].center.y;

  if ((q->capstones[b].center.x - h0.x) * -hd.y +
          (q->capstones[b].center.y - h0.y) * hd.x >
      0) {
    int swap = a;
    a = c;
    c = swap;
    hd.x = -hd.x;
    hd.y = -hd.y;
  }

  qr = &q->grids[q->num_grids];
  memset(qr, 0, sizeof(*qr));
  qr->caps[0] = a;
  qr->caps[1] = b;
  qr->caps[2] = c;
  qr->align_region = -1;

  for (int i = 0; i < 3; i++) {
    struct quirc_capstone *cap = &q->capstones[qr->caps[i]];
    if (!rotate_capstone(cap, &h0, &hd))
      return;
  }

  enum version_confirm size_confirmed = measure_grid_size(q, q->num_grids);

  if (qr->grid_size < 21)
    return;

  if (qr->grid_size > 177)
    return;

  if (!line_intersect(&q->capstones[a].corners[0], &q->capstones[a].corners[1],
                      &q->capstones[c].corners[0], &q->capstones[c].corners[3],
                      &qr->align))
    return;

  /* From version 7 on a size no version block confirms is checked */
  if (size_confirmed == VERSION_UNCONFIRMED && qr->grid_size >= 45)
    check_grid_size(q, q->num_grids);

  if (qr->grid_size > 21) {
    int ux, uy, vx, vy;
    bool have_vec = far_corner_half_module(q, qr, 1, &ux, &uy) &&
                    far_corner_half_module(q, qr, 3, &vx, &vy);
    bool found = have_vec && find_alignment_within(q, q->num_grids,
                                                   ALIGNMENT_PATTERN_MAX_ERRORS,
                                                   true, ux, uy, vx, vy);
    if (!found && have_vec && size_confirmed != VERSION_BY_CORNERS &&
        qr->grid_size >= 45) {
      /* Bleed that shifted the finder corners also thins the pattern's rings
       * past what the search accepts, and shifts the finder edges its start
       * point was drawn from.  Search once more from the finder centres, which
       * bleed leaves in place, a little more leniently.  The centre module has
       * frayed too, so the match's own centre stands, not its region's. */
      struct quirc_point edges = qr->align;
      affine_alignment(q, qr);
      if (!find_alignment_within(q, q->num_grids, ALIGNMENT_BLEED_MAX_ERRORS,
                                 false, ux, uy, vx, vy))
        qr->align = edges;
    } else if (qr->align_region >= 0) {
      /* Use the centroid of the alignment region, not the seed point.
       * The seed is just the first pixel the spiral search landed on,
       * which can be at the edge of the region rather than its center.
       * This offset skews the perspective transform and causes decode
       * failures, especially for low-version QR codes captured at
       * high resolution where each module consists of many pixels. */
      struct quirc_region *areg = &q->regions[qr->align_region];
      int code = qr->align_region;
      long sum_x = 0, sum_y = 0;
      int n = 0;
      for (int sy = areg->y0; sy <= areg->y1; sy++) {
        for (int sx = areg->x0; sx <= areg->x1; sx++) {
          if (q->pixels[sy * q->w + sx] == code) {
            sum_x += sx;
            sum_y += sy;
            n++;
          }
        }
      }
      if (n > 0) {
        qr->align.x = (int)(sum_x / n);
        qr->align.y = (int)(sum_y / n);
      } else {
        memcpy(&qr->align, &areg->seed, sizeof(qr->align));
      }
    }
  }

  if (!setup_qr_perspective(q, q->num_grids))
    return;

  for (int i = 0; i < 3; i++)
    q->capstones[qr->caps[i]].qr_grid = q->num_grids;

  q->num_grids++;
}

/*
 * Geometric grouping: detect right-angle triangles formed by capstone centers.
 *
 * In a valid QR code the three finder patterns always form a right-angle
 * triangle.  The right-angle vertex is the "top-left" capstone in QR
 * terminology.  We detect this directly from image-space distances using the
 * Pythagorean theorem, which is far more robust than perspective_unmap when
 * the QR code is viewed at a steep angle or is very dense.
 */
ALWAYS_INLINE float dist2(const struct quirc_point *a,
                          const struct quirc_point *b) {
  float dx = (float)(a->x - b->x);
  float dy = (float)(a->y - b->y);
  return dx * dx + dy * dy;
}

/* Maximum candidate triplets to keep (insertion-sorted, evicting worst). */
#define MAX_CANDIDATES 96

struct triplet_candidate {
  uint8_t leg1, vertex, leg2;
  float score; /* higher = better (leg_ratio * (1 - pyth_error), tighter wins
                  ties) */
};

static void geometric_grouping(struct k_quirc *q) {
  int n = q->num_capstones;
  struct triplet_candidate candidates[MAX_CANDIDATES];
  int ncand = 0;
  float inv_frame_d2 =
      1.0f / ((float)q->w * (float)q->w + (float)q->h * (float)q->h + 1.0f);

  /* Collect top right-angle triplets (keeping the best MAX_CANDIDATES so early
   * cross-code triplets cannot crowd out later codes in multi-QR frames). */
  for (int i = 0; i < n - 2; i++) {
    for (int j = i + 1; j < n - 1; j++) {
      for (int k = j + 1; k < n; k++) {

        float d2_ij = dist2(&q->capstones[i].center, &q->capstones[j].center);
        float d2_ik = dist2(&q->capstones[i].center, &q->capstones[k].center);
        float d2_jk = dist2(&q->capstones[j].center, &q->capstones[k].center);

        /* Find hypotenuse (longest side).  The vertex opposite it has the
         * right angle and corresponds to the top-left finder pattern. */
        float d2_hyp, d2_a, d2_b;
        int vertex, leg1, leg2;

        if (d2_jk >= d2_ij && d2_jk >= d2_ik) {
          d2_hyp = d2_jk;
          d2_a = d2_ij;
          d2_b = d2_ik;
          vertex = i;
          leg1 = j;
          leg2 = k;
        } else if (d2_ik >= d2_ij && d2_ik >= d2_jk) {
          d2_hyp = d2_ik;
          d2_a = d2_ij;
          d2_b = d2_jk;
          vertex = j;
          leg1 = i;
          leg2 = k;
        } else {
          d2_hyp = d2_ij;
          d2_a = d2_ik;
          d2_b = d2_jk;
          vertex = k;
          leg1 = i;
          leg2 = j;
        }

        /* Pythagorean check: a² + b² ≈ c²  (right-angle test) */
        float expected = d2_a + d2_b;
        if (expected < 100.0f)
          continue;

        float pyth_error = fabsf(1.0f - d2_hyp / expected);
        if (pyth_error > 0.25f)
          continue;

        /* Leg ratio: reject if legs are wildly different (squared) */
        float leg_ratio = (d2_a < d2_b) ? d2_a / d2_b : d2_b / d2_a;
        if (leg_ratio < 0.1f)
          continue;

        /* Prefer square right-angle triangles; break near-ties toward tighter
         * triplets so cross-QR squares in multi-code frames do not steal
         * capstones from individual codes. */
        float score =
            leg_ratio * (1.0f - pyth_error) - 0.01f * (d2_hyp * inv_frame_d2);
        if (ncand == MAX_CANDIDATES && score <= candidates[ncand - 1].score)
          continue;

        int pos = (ncand < MAX_CANDIDATES) ? ncand++ : MAX_CANDIDATES - 1;
        while (pos > 0 && candidates[pos - 1].score < score) {
          candidates[pos] = candidates[pos - 1];
          pos--;
        }
        candidates[pos].leg1 = (uint8_t)leg1;
        candidates[pos].vertex = (uint8_t)vertex;
        candidates[pos].leg2 = (uint8_t)leg2;
        candidates[pos].score = score;
      }
    }
  }

  /* Record grids in score order, skipping capstones already used */
  for (int i = 0; i < ncand; i++) {
    if (q->num_grids >= QUIRC_MAX_GRIDS)
      return;
    int l1 = candidates[i].leg1;
    int v = candidates[i].vertex;
    int l2 = candidates[i].leg2;
    if (q->capstones[l1].qr_grid >= 0 || q->capstones[v].qr_grid >= 0 ||
        q->capstones[l2].qr_grid >= 0)
      continue;
    record_qr_grid(q, l1, v, l2);
  }
}

static void pixels_setup(struct k_quirc *q) {
  if (sizeof(*q->image) == sizeof(*q->pixels)) {
    q->pixels = (quirc_pixel_t *)q->image;
  } else {
    int total = q->w * q->h;
    for (int i = 0; i < total; i++)
      q->pixels[i] = q->image[i];
  }
}

/*
 * Public identification function
 */
void k_quirc_identify(struct k_quirc *q, bool find_inverted) {
  if (!q)
    return;

#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
  q->dilation_ring = 0;
  q->dilation_white = 0;
#endif
  pixels_setup(q);

  /* Threshold and scan even rows while each row is still hot in L1D cache.
   * Candidates are drained once the full frame is binarized; if the fixed
   * queue fills, remaining even rows fall back to finder_scan(). */
  struct finder_cand cands[K_QUIRC_FINDER_CAND_MAX];
  int cand_count = 0;
  int overflow_y = -1;
  threshold_and_scan_even(q, cands, K_QUIRC_FINDER_CAND_MAX, &cand_count,
                          &overflow_y);

  for (int i = 0; i < cand_count; i++) {
    int pb[5] = {cands[i].pb[0], cands[i].pb[1], cands[i].pb[2], cands[i].pb[3],
                 cands[i].pb[4]};
    test_capstone(q, cands[i].x, cands[i].y, pb);
  }
  if (UNLIKELY(overflow_y >= 0)) {
    for (int i = overflow_y; i < q->h; i += 2)
      finder_scan(q, i);
  }

  /* A finder shows on several rows, so every other row finds it at half the
   * cost; the rows between are for when that came up short.  Scan bottom-up so
   * the rows most recently written by binarization hit L2 cache. */
  if (q->num_capstones < 3) {
    int last_odd = (q->h - 1) - (((q->h - 1) & 1) == 0);
    for (int i = last_odd; i >= 1; i -= 2)
      finder_scan(q, i);
  }

#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
  /* Every capstone found above has contributed its finder areas.  Correct the
   * offset now, before grouping: the measurement does not depend on a grid
   * forming, so a frame that finds finders but fails to group still steers the
   * next one.  Consuming the sums here is also what keeps the inverted retry
   * out of them -- there the finders' ink is the frame's light, so the areas
   * it gathers call for the opposite correction. */
  update_threshold_offset(q);
#endif

  geometric_grouping(q);

#ifdef K_QUIRC_INVERTED_RETRY
  if (q->num_grids == 0 && find_inverted) {
    K_QUIRC_YIELD();
    q->num_regions = QUIRC_PIXEL_REGION;
    q->num_capstones = 0;
    q->num_grids = 0;

    invert_binarized(q);

    for (int i = 0; i < q->h; i += 2)
      finder_scan(q, i);
    if (q->num_capstones < 3) {
      for (int i = 1; i < q->h; i += 2)
        finder_scan(q, i);
    }

    geometric_grouping(q);
  }
#else
  (void)find_inverted;
#endif
}
