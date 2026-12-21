/*
 * Noise in a finder ring regression test.
 *
 * A finder is accepted only if the column, the row and both diagonals through
 * its stone read 1:1:3:1:1.  On a dim camera frame binarized by a local
 * threshold a single light pixel can sit in a ring right on one of those
 * lines: the ring's run there is one pixel instead of a module, the ratio
 * fails, and the finder is lost although every other line through it is
 * clean.  A SeedQR on paper at 25 cm in the evening lost its top-left finder
 * this way.
 *
 * A clean vector is decoded once to find its three finders, then a short
 * light dash is cut into each ring, one pixel from its inner edge, across the
 * column, the row, or either diagonal through the stone's centre.  The code
 * must still decode.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "k_quirc.h"
#include "k_quirc_internal.h"
#include "test_image.h"

#ifndef NOISE_VECTOR
#define NOISE_VECTOR                                                           \
  "convergence/vectors/cv_v06_ppm08_sig000_ev00_ink00_gr00_tilt00.png"
#endif

#define DARK_BELOW 128
#define LIGHT 255
#define DASH_HALF 2 /* dash of 2 * DASH_HALF + 1 pixels */

/* Decodes one frame in a fresh context.  If `centres` is given, the finders'
 * centres are copied to it and their number returned through `n_centres`. */
static int decodes(const uint8_t *image, int w, int h,
                   struct quirc_point *centres, int *n_centres) {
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

  if (centres) {
    *n_centres = q->num_capstones < 3 ? q->num_capstones : 3;
    for (int i = 0; i < *n_centres; i++)
      centres[i] = q->capstones[i].center;
  }

  int decoded = 0;
  int count = k_quirc_count(q);
  for (int i = 0; i < count && !decoded; i++) {
    k_quirc_result_t result;
    if (k_quirc_decode(q, i, &result) == K_QUIRC_SUCCESS)
      decoded = 1;
  }
  k_quirc_destroy(q);
  return decoded;
}

static int dark(const uint8_t *img, int w, int h, int x, int y) {
  return x >= 0 && y >= 0 && x < w && y < h && img[y * w + x] < DARK_BELOW;
}

/* Walks from the centre (cx, cy) along (dx, dy) over the stone and the gap to
 * the ring, then lights a dash across the walk, one pixel into the ring.
 * On diagonals, steps along (-dy, dx) skip every other diagonal parity, so
 * each step is bridged by one adjacent pixel to cover five consecutive
 * diagonals (-2..+2), matching the five-pixel axis-aligned dash.
 * Returns 0 if the ring is not where a finder's would be. */
static int cut_ring(uint8_t *img, int w, int h, int cx, int cy, int dx,
                    int dy) {
  int x = cx, y = cy;
  while (dark(img, w, h, x, y))
    x += dx, y += dy;
  while (x >= 0 && y >= 0 && x < w && y < h && !dark(img, w, h, x, y))
    x += dx, y += dy;
  /* (x, y) is the ring's first pixel; the dash goes on the next one */
  x += dx, y += dy;
  if (!dark(img, w, h, x, y))
    return 0;
  int half = (dx && dy) ? 1 : DASH_HALF;
  for (int i = -half; i <= half; i++) {
    int px = x - i * dy, py = y + i * dx;
    if (px >= 0 && py >= 0 && px < w && py < h)
      img[py * w + px] = LIGHT;
    if (dx && dy && i < half) {
      int bx = px - dy;
      if (bx >= 0 && py >= 0 && bx < w && py < h)
        img[py * w + bx] = LIGHT;
    }
  }
  return 1;
}

/* Resamples `src` (w x h) by nearest neighbour into a freshly allocated
 * (out_w x out_h) frame, so the test also exercises larger finder stones
 * (e.g. 12 ppm, where an over-wide diagonal shift fails on every row). */
static uint8_t *scale_nn(const uint8_t *src, int w, int h, int out_w,
                         int out_h) {
  uint8_t *dst = malloc((size_t)out_w * (size_t)out_h);
  if (!dst)
    return NULL;
  for (int y = 0; y < out_h; y++) {
    const uint8_t *srow = src + (size_t)(y * h / out_h) * (size_t)w;
    uint8_t *drow = dst + (size_t)y * (size_t)out_w;
    for (int x = 0; x < out_w; x++)
      drow[x] = srow[x * w / out_w];
  }
  return dst;
}

static int run_cuts(const uint8_t *src, int w, int h, const char *label) {
  size_t n = (size_t)w * (size_t)h;
  uint8_t *frame = malloc(n);
  if (!frame)
    return 1;

  struct quirc_point centres[3];
  int n_centres = 0;
  if (decodes(src, w, h, centres, &n_centres) != 1 || n_centres != 3) {
    printf("FAIL: %s did not decode with three finders\n", label);
    free(frame);
    return 1;
  }

  printf("Light dash in every finder ring on %s (%dx%d)\n\n", label, w, h);

  static const struct {
    const char *name;
    int dx, dy;
  } cuts[] = {
      {"column, above the stone", 0, -1},
      {"row, left of the stone", -1, 0},
      {"diagonal, down-right", 1, 1},
      {"diagonal, up-right", 1, -1},
  };
  int num_cuts = (int)(sizeof(cuts) / sizeof(cuts[0]));

  int failures = 0;
  for (int c = 0; c < num_cuts; c++) {
    memcpy(frame, src, n);
    int cut = 0;
    for (int i = 0; i < 3; i++)
      cut += cut_ring(frame, w, h, centres[i].x, centres[i].y, cuts[c].dx,
                      cuts[c].dy);
    int ok = cut == 3 && decodes(frame, w, h, NULL, NULL) == 1;
    printf("  %-26s %s\n", cuts[c].name, ok ? "decoded" : "NOT decoded");
    if (!ok)
      failures++;
  }

  free(frame);
  return failures;
}

int main(int argc, char **argv) {
  const char *path = (argc > 1) ? argv[1] : NOISE_VECTOR;

  int w, h;
  uint8_t *src = test_load_png(path, &w, &h);
  if (!src) {
    fprintf(stderr, "error: cannot load '%s'\n", path);
    return 1;
  }

  int failures = run_cuts(src, w, h, path);

  int sw = (w * 3) / 2, sh = (h * 3) / 2;
  if (sw <= K_QUIRC_MAX_IMAGE_DIM && sh <= K_QUIRC_MAX_IMAGE_DIM) {
    uint8_t *scaled = scale_nn(src, w, h, sw, sh);
    if (!scaled) {
      test_free_image(src);
      return 1;
    }
    printf("\n");
    failures += run_cuts(scaled, sw, sh, "1.5x scaled");
    free(scaled);
  }

  test_free_image(src);

  if (failures) {
    printf("\nFAIL: %d case(s) did not decode\n", failures);
    return 1;
  }
  printf("\nPASS\n");
  return 0;
}
