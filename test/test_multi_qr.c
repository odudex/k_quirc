/*
 * Multi-QR per frame and result-capping test.
 *
 * Composites four QR codes into one frame to exercise k_quirc_count() > 1,
 * multi-index k_quirc_decode(), out-of-range index rejection, and
 * k_quirc_decode_grayscale() max_results capping without buffer overrun.
 * Eight codes packed edge to edge, the most a frame can return, then check that
 * triplets of finders from different codes do not crowd out the real ones.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "k_quirc.h"
#include "test_image.h"

static int failures;

static void check(int ok, const char *what) {
  if (ok)
    return;
  fprintf(stderr, "FAIL %s\n", what);
  failures++;
}

/* Side of the tile's code with its quiet zone: 29 modules of 10 pixels */
#define CODE_PX 290
#define SHEET_CODES 8

static void blit(uint8_t *dst, int dw, const uint8_t *src, int stride, int sw,
                 int sh, int ox, int oy, bool invert) {
  for (int y = 0; y < sh; y++) {
    uint8_t *row = dst + (size_t)(oy + y) * (size_t)dw + (size_t)ox;
    const uint8_t *srow = src + (size_t)y * (size_t)stride;
    if (!invert) {
      memcpy(row, srow, (size_t)sw);
    } else {
      for (int x = 0; x < sw; x++)
        row[x] = (uint8_t)(255 - srow[x]);
    }
  }
}

/* Every code of a sheet with nothing but quiet zones between them must read. */
static void test_packed_sheet(const uint8_t *tile, int sw, int sh, int cols) {
  static k_quirc_result_t results[SHEET_CODES];
  const int rows = SHEET_CODES / cols;
  const int w = cols * CODE_PX, h = rows * CODE_PX;
  const uint8_t *code = tile + (size_t)((sh - CODE_PX) / 2) * (size_t)sw +
                        (size_t)((sw - CODE_PX) / 2);

  uint8_t *sheet = malloc((size_t)w * (size_t)h);
  check(sheet != NULL, "alloc sheet");
  if (!sheet)
    return;
  for (int i = 0; i < SHEET_CODES; i++)
    blit(sheet, w, code, sw, CODE_PX, CODE_PX, (i % cols) * CODE_PX,
         (i / cols) * CODE_PX, true);

  int got = k_quirc_decode_grayscale(sheet, w, h, results, SHEET_CODES, false);
  if (got != SHEET_CODES)
    fprintf(stderr, "  %dx%d sheet: read %d codes (expected %d)\n", cols, rows,
            got, SHEET_CODES);
  check(got == SHEET_CODES, "read every code of a packed sheet");
  for (int i = 0; i < got; i++)
    check(strcmp((const char *)results[i].data.payload, "V01:ABCDEFGHIJ") == 0,
          "packed sheet payload matches");
  free(sheet);
}

int main(void) {
  int sw, sh;
  /* Use a clean v1 vector (negated to dark-on-light) so 4 copies fit easily
   * inside QUIRC_MAX_REGIONS=254 and 960x960. */
  uint8_t *tile = test_load_png(TILE_VECTOR, &sw, &sh);
  check(tile != NULL, "load tile vector");
  if (!tile)
    return 1;

  int cw = sw * 2;
  int ch = sh * 2;
  uint8_t *canvas = malloc((size_t)cw * (size_t)ch);
  check(canvas != NULL, "alloc canvas");
  if (!canvas) {
    test_free_image(tile);
    return 1;
  }

  blit(canvas, cw, tile, sw, sw, sh, 0, 0, true);
  blit(canvas, cw, tile, sw, sw, sh, sw, 0, true);
  blit(canvas, cw, tile, sw, sw, sh, 0, sh, true);
  blit(canvas, cw, tile, sw, sw, sh, sw, sh, true);

  k_quirc_t *q = k_quirc_new();
  check(q != NULL && k_quirc_resize(q, cw, ch) == 0, "init decoder");
  if (q) {
    uint8_t *buf = k_quirc_begin(q, NULL, NULL);
    check(buf != NULL, "begin multi-QR frame");
    if (buf) {
      memcpy(buf, canvas, (size_t)cw * (size_t)ch);
      k_quirc_end(q, false);

      int count = k_quirc_count(q);
      if (count != 4)
        fprintf(stderr, "  detected %d codes (expected 4)\n", count);
      check(count == 4, "detect all 4 QR codes");

      unsigned quadrants = 0;
      for (int i = 0; i < count; i++) {
        k_quirc_result_t res;
        k_quirc_error_t err = k_quirc_decode(q, i, &res);
        check(err == K_QUIRC_SUCCESS && res.valid, "decode QR index");
        check(res.data.version == 1 &&
                  strcmp((const char *)res.data.payload, "V01:ABCDEFGHIJ") == 0,
              "payload matches");
        int cx = (res.corners[0].x + res.corners[2].x) / 2;
        int cy = (res.corners[0].y + res.corners[2].y) / 2;
        int quad = (cx >= sw ? 1 : 0) | (cy >= sh ? 2 : 0);
        quadrants |= 1u << quad;
      }
      check(quadrants == 0x0fu, "all 4 quadrants represented");

      /* Out-of-range indices must fail cleanly without touching valid state. */
      k_quirc_result_t bad;
      check(k_quirc_decode(q, -1, &bad) == K_QUIRC_ERROR_INVALID_GRID_SIZE &&
                !bad.valid,
            "reject index -1");
      check(k_quirc_decode(q, count, &bad) == K_QUIRC_ERROR_INVALID_GRID_SIZE &&
                !bad.valid,
            "reject index == count");
    }
    k_quirc_destroy(q);
  }

  /* k_quirc_decode_grayscale must cap at max_results without writing past it.
   */
  k_quirc_result_t results[3];
  memset(results, 0xa5, sizeof(results));
  int got = k_quirc_decode_grayscale(canvas, cw, ch, results, 2, false);
  if (got != 2)
    fprintf(stderr, "  decode_grayscale returned %d (expected 2)\n", got);
  check(got == 2, "decode_grayscale caps at max_results=2");
  if (got == 2)
    check(results[0].valid && results[1].valid, "first 2 results valid");
  const uint8_t *canary = (const uint8_t *)&results[2];
  int untouched = 1;
  for (size_t i = 0; i < sizeof(results[2]); i++) {
    if (canary[i] != 0xa5) {
      untouched = 0;
      break;
    }
  }
  check(untouched, "decode_grayscale does not write past max_results");

  check(sw >= CODE_PX && sh >= CODE_PX, "tile holds the whole code");
  if (sw >= CODE_PX && sh >= CODE_PX) {
    test_packed_sheet(tile, sw, sh, 4);
    test_packed_sheet(tile, sw, sh, 2);
  }

  free(canvas);
  test_free_image(tile);

  if (failures) {
    fprintf(stderr, "multi-qr: %d failure(s)\n", failures);
    return 1;
  }
  printf("multi-qr: 4 and 8 codes per frame and max_results cap OK\n");
  return 0;
}
