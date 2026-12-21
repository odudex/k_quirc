/*
 * Foreshortened finder regression test.
 *
 * A code seen at an angle is narrower one way than the other: tilted 45
 * degrees about the vertical, a module of four pixels is under three wide,
 * and narrower still on the side away from the camera.  A row through such a
 * finder reads 2,3,9,3,3.  The row scan took the module for the mean of rings
 * and gaps rounded down, 2 pixels, wanted a stone of 5 to 7, and turned away
 * every row of the finder.  Columns and diagonals are judged against their
 * span, so the same code flattened instead of narrowed was read.  A screen
 * tilted to one side decoded; tilted as far to the other, which puts two
 * finders on the far side, it did not.
 *
 * A clean vector is narrowed, then flattened, to every module pitch from 2.6
 * to 4.0 pixels by averaging the columns (or rows) each new one covers.  It
 * must decode to the same payload at every pitch, either way.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "k_quirc.h"
#include "test_image.h"

#ifndef SQUEEZE_VECTOR
#define SQUEEZE_VECTOR                                                         \
  "convergence/vectors/cv_v06_ppm08_sig000_ev00_ink00_gr00_tilt00.png"
#endif

#define VECTOR_PITCH 8 /* pixels a module in the vector */
#define MIN_PITCH_TENTHS 26
#define MAX_PITCH_TENTHS 40

static k_quirc_result_t result;

/* Decodes one frame in a fresh context into `result`. */
static int decodes(const uint8_t *image, int w, int h) {
  k_quirc_t *q = k_quirc_new();
  if (!q)
    return -1;
  if (k_quirc_resize(q, w, h) < 0) {
    k_quirc_destroy(q);
    return -1;
  }
  uint8_t *buf = k_quirc_begin(q, NULL, NULL);
  if (!buf) {
    k_quirc_destroy(q);
    return -1;
  }
  memcpy(buf, image, (size_t)w * (size_t)h);
  k_quirc_end(q, false);

  int decoded = 0;
  int count = k_quirc_count(q);
  for (int i = 0; i < count && !decoded; i++)
    decoded = k_quirc_decode(q, i, &result) == K_QUIRC_SUCCESS;
  k_quirc_destroy(q);
  return decoded;
}

/* Resamples `src` (w x h) to out_w columns, each the mean of the span of
 * source columns it covers, in a freshly allocated frame. */
static uint8_t *narrow(const uint8_t *src, int w, int h, int out_w) {
  uint8_t *dst = malloc((size_t)out_w * (size_t)h);
  if (!dst)
    return NULL;
  for (int x = 0; x < out_w; x++) {
    /* The span, in units of 1/out_w of a source column */
    int from = x * w, to = from + w;
    for (int y = 0; y < h; y++) {
      const uint8_t *row = src + (size_t)y * (size_t)w;
      unsigned sum = 0;
      for (int i = from / out_w; i * out_w < to; i++) {
        int lo = i * out_w > from ? i * out_w : from;
        int hi = (i + 1) * out_w < to ? (i + 1) * out_w : to;
        sum += (unsigned)(hi - lo) * row[i];
      }
      dst[(size_t)y * (size_t)out_w + x] =
          (uint8_t)((sum + (unsigned)w / 2) / (unsigned)w);
    }
  }
  return dst;
}

/* `src` (w x h) with rows and columns exchanged, freshly allocated. */
static uint8_t *transposed(const uint8_t *src, int w, int h) {
  uint8_t *dst = malloc((size_t)w * (size_t)h);
  if (!dst)
    return NULL;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      dst[(size_t)x * (size_t)h + y] = src[(size_t)y * (size_t)w + x];
  return dst;
}

int main(int argc, char **argv) {
  const char *path = (argc > 1) ? argv[1] : SQUEEZE_VECTOR;

  int w, h;
  uint8_t *src = test_load_png(path, &w, &h);
  if (!src) {
    fprintf(stderr, "error: cannot load '%s'\n", path);
    return 1;
  }
  uint8_t *turned = transposed(src, w, h);
  if (!turned) {
    test_free_image(src);
    return 1;
  }

  static uint8_t payload[sizeof(result.data.payload)];
  if (decodes(src, w, h) != 1) {
    printf("FAIL: clean vector did not decode\n");
    free(turned);
    test_free_image(src);
    return 1;
  }
  int payload_len = result.data.payload_len;
  memcpy(payload, result.data.payload, (size_t)payload_len);

  printf("%s (%dx%d) at %d pixels a module, narrowed and flattened\n\n", path,
         w, h, VECTOR_PITCH);

  int failures = 0;
  for (int tenths = MIN_PITCH_TENTHS; tenths <= MAX_PITCH_TENTHS; tenths++) {
    int out_w = (w * tenths + 5 * VECTOR_PITCH) / (10 * VECTOR_PITCH);
    int out_h = (h * tenths + 5 * VECTOR_PITCH) / (10 * VECTOR_PITCH);

    /* Narrowed: out_w x h.  Flattened: w x out_h, narrowed while turned. */
    uint8_t *narrowed = narrow(src, w, h, out_w);
    uint8_t *lying = narrow(turned, h, w, out_h);
    uint8_t *flattened = lying ? transposed(lying, out_h, w) : NULL;
    if (!narrowed || !flattened) {
      free(narrowed);
      free(lying);
      free(flattened);
      free(turned);
      test_free_image(src);
      return 1;
    }

    const struct {
      const char *name;
      const uint8_t *image;
      int w, h;
    } cases[] = {
        {"narrowed", narrowed, out_w, h},
        {"flattened", flattened, w, out_h},
    };
    for (int c = 0; c < 2; c++) {
      int ok = decodes(cases[c].image, cases[c].w, cases[c].h) == 1 &&
               result.data.payload_len == payload_len &&
               !memcmp(result.data.payload, payload, (size_t)payload_len);
      printf("  %d.%d px a module, %-9s  %s\n", tenths / 10, tenths % 10,
             cases[c].name, ok ? "decoded" : "NOT decoded");
      failures += !ok;
    }

    free(narrowed);
    free(lying);
    free(flattened);
  }

  free(turned);
  test_free_image(src);

  if (failures) {
    printf("\nFAIL: %d squeezed frame(s) did not decode\n", failures);
    return 1;
  }
  printf("\nPASS\n");
  return 0;
}
