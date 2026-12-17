/*
 * Alternate compile-time configuration smoke test.
 *
 * Built WITHOUT K_QUIRC_BILINEAR_THRESHOLD, K_QUIRC_ADAPTIVE_THRESHOLD, and
 * K_QUIRC_INVERTED_RETRY, and WITH K_QUIRC_DEBUG. Exercises the global Otsu
 * fallback path, fixed-offset stubs, ignored find_inverted, and
 * k_quirc_get_debug_info().
 */
#include <stdio.h>
#include <string.h>

#include "k_quirc.h"
#include "k_quirc_internal.h"
#include "test_image.h"

#ifdef K_QUIRC_BILINEAR_THRESHOLD
#error "build this test without K_QUIRC_BILINEAR_THRESHOLD"
#endif
#ifdef K_QUIRC_ADAPTIVE_THRESHOLD
#error "build this test without K_QUIRC_ADAPTIVE_THRESHOLD"
#endif
#ifdef K_QUIRC_INVERTED_RETRY
#error "build this test without K_QUIRC_INVERTED_RETRY"
#endif
#ifndef K_QUIRC_DEBUG
#error "build this test with K_QUIRC_DEBUG"
#endif

static int failures;

static void check(int ok, const char *what) {
  if (ok)
    return;
  fprintf(stderr, "FAIL %s\n", what);
  failures++;
}

int main(void) {
  int w, h;
  uint8_t *normal = test_load_png(NORMAL_VECTOR, &w, &h);
  check(normal != NULL, "load normal vector");
  if (!normal)
    return 1;

  /* Fixed-offset stubs when K_QUIRC_ADAPTIVE_THRESHOLD is disabled. */
  k_quirc_set_threshold_offset(25);
  check(k_quirc_get_threshold_offset() == 0, "global offset stub stays 0");

  check(k_quirc_get_debug_info(NULL) == NULL, "debug info NULL context");

  k_quirc_t *q = k_quirc_new();
  check(q != NULL && k_quirc_resize(q, w, h) == 0, "init decoder");
  if (q) {
    k_quirc_set_threshold_offset_for(q, 25);
    check(k_quirc_get_threshold_offset_for(q) == 0,
          "instance offset stub stays 0");

    /* Global Otsu path must decode a clean dark-on-light QR code. */
    uint8_t *buf = k_quirc_begin(q, NULL, NULL);
    check(buf != NULL, "begin normal frame");
    if (buf) {
      memcpy(buf, normal, (size_t)w * (size_t)h);
      k_quirc_end(q, false);

      check(k_quirc_count(q) == 1, "global Otsu detects 1 code");
      k_quirc_result_t result;
      check(k_quirc_decode(q, 0, &result) == K_QUIRC_SUCCESS && result.valid &&
                result.data.version == 6,
            "global Otsu decodes v6 code");

      const k_quirc_debug_info_t *dbg = k_quirc_get_debug_info(q);
      check(dbg != NULL, "debug info non-NULL");
      if (dbg) {
        check(dbg->pixels != NULL, "debug info pixels non-NULL");
        check(dbg->w == w && dbg->h == h, "debug info dimensions");
        check(dbg->num_grids == 1 && dbg->grids[0].grid_size == 41,
              "debug info grid");
        check(dbg->num_capstones >= 3, "debug info capstones");
        check(dbg->threshold_offset == 0, "debug info threshold_offset");
      }
    }
    k_quirc_destroy(q);
  }
  test_free_image(normal);

  /* Without K_QUIRC_INVERTED_RETRY, find_inverted=true must be ignored. */
  int iw, ih;
  uint8_t *inv = test_load_png(INVERTED_VECTOR, &iw, &ih);
  check(inv != NULL, "load inverted vector");
  if (inv) {
    k_quirc_result_t res;
    check(k_quirc_decode_grayscale(inv, iw, ih, &res, 1, true) == 0,
          "find_inverted ignored without K_QUIRC_INVERTED_RETRY");
    test_free_image(inv);
  }

  if (failures) {
    fprintf(stderr, "build configs: %d failure(s)\n", failures);
    return 1;
  }
  printf("build configs: global Otsu, debug info, disabled flags OK\n");
  return 0;
}
