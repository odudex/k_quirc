/*
 * Flood-fill stack exhaustion and region-cap resilience test.
 *
 * Built with a tiny QUIRC_FLOOD_FILL_STACK=16 so convoluted black regions
 * reliably overflow the span stack. Verifies graceful skipping (area == 0,
 * no OOB writes or hangs under ASan/UBSan) and region-table exhaustion on a
 * frame packed with finders.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/k_quirc_identify.c"

#if QUIRC_FLOOD_FILL_STACK != 16
#error "build this test with QUIRC_FLOOD_FILL_STACK=16"
#endif

static int failures;

static void check(int ok, const char *what) {
  if (ok)
    return;
  fprintf(stderr, "FAIL %s\n", what);
  failures++;
}

/* Draw a comb pattern with many downward teeth connected by a top bar:
 * filling from the bottom of one tooth forces > 16 queued spans. */
static void test_stack_overflow(void) {
  const int W = 256, H = 256;
  k_quirc_t *q = k_quirc_new();
  check(q != NULL && k_quirc_resize(q, W, H) == 0, "init comb decoder");
  if (!q)
    return;

  memset(q->pixels, QUIRC_PIXEL_WHITE,
         (size_t)W * (size_t)H * sizeof(*q->pixels));
  q->num_regions = QUIRC_PIXEL_REGION;

  /* Horizontal bar connecting 62 vertical teeth, alternating rows of holes */
  for (int x = 4; x < W - 4; x++)
    q->pixels[10 * W + x] = QUIRC_PIXEL_BLACK;
  for (int x = 4; x < W - 4; x += 4) {
    for (int y = 10; y < 200; y++) {
      q->pixels[y * W + x] = QUIRC_PIXEL_BLACK;
      if ((y % 4) == 0 && x + 2 < W - 4)
        q->pixels[y * W + x + 1] = QUIRC_PIXEL_BLACK;
    }
  }

  int rcode = region_code(q, 4, 190);
  /* Overflowed region is rejected by region_code() (-1) and leaves its slot
   * recorded with count == 0. */
  check(rcode == -1, "comb overflows stack and returns -1");
  check(q->num_regions == QUIRC_PIXEL_REGION + 1, "comb consumed one region");
  check(q->regions[QUIRC_PIXEL_REGION].count == 0,
        "overflowed region has count == 0");

  k_quirc_destroy(q);
}

/* Pack a frame with more finders than there are region labels for, at two
 * labels each.  k_quirc_end() must stop at QUIRC_MAX_REGIONS and leave the
 * finders it had no label for untouched. */
static void test_region_cap(void) {
  const int W = 320, H = 320;
  const int M = 2, PITCH = 9 * M; /* 7-module finders, 2 modules apart */
  k_quirc_t *q = k_quirc_new();
  check(q != NULL && k_quirc_resize(q, W, H) == 0, "init region cap decoder");
  if (!q)
    return;

  uint8_t *buf = k_quirc_begin(q, NULL, NULL);
  check(buf != NULL, "begin region cap frame");
  if (buf) {
    const int n = W / PITCH;
    for (int y = 0; y < H; y++) {
      for (int x = 0; x < W; x++) {
        int u = (x % PITCH) / M - 1, v = (y % PITCH) / M - 1;
        int ring = abs(u - 3) > abs(v - 3) ? abs(u - 3) : abs(v - 3);
        int dark = x < n * PITCH && y < n * PITCH && (ring == 3 || ring <= 1);
        buf[y * W + x] = dark ? 20 : 235;
      }
    }
    k_quirc_end(q, false);
    check(q->num_regions == QUIRC_MAX_REGIONS, "region table fills up");

    int last = (n - 1) * PITCH + 4 * M; /* stone of the bottom right finder */
    check(q->pixels[last * W + last] == QUIRC_PIXEL_BLACK,
          "finder past the cap stays unlabelled");
    check(region_code(q, last, last) == -1, "no label left returns -1");
    check(q->num_regions == QUIRC_MAX_REGIONS, "refusal consumes no region");
  }

  k_quirc_destroy(q);
}

/* Run full k_quirc_end() on a noisy pattern with finder-like runs, whose fills
 * are mostly abandoned part way. */
static void test_noisy_frame(void) {
  const int W = 320, H = 320;
  k_quirc_t *q = k_quirc_new();
  check(q != NULL && k_quirc_resize(q, W, H) == 0, "init noise decoder");
  if (!q)
    return;

  uint8_t *buf = k_quirc_begin(q, NULL, NULL);
  check(buf != NULL, "begin noise frame");
  if (buf) {
    uint32_t state = 0x12345678u;
    for (int y = 0; y < H; y++) {
      for (int x = 0; x < W; x++) {
        /* Mix 1:1:3:1:1 finder-like stripes with deterministic noise */
        state = state * 1664525u + 1013904223u;
        int pat = (x % 14);
        int stripe =
            (pat == 0 || pat == 1 || (pat >= 4 && pat <= 9) || pat == 12);
        buf[y * W + x] = (stripe ^ ((state >> 29) == 0)) ? 20 : 235;
      }
    }
    k_quirc_end(q, false);
    int abandoned = 0;
    for (int i = QUIRC_PIXEL_REGION; i < q->num_regions; i++)
      abandoned += q->regions[i].count == 0;
    check(abandoned > 0, "noise makes k_quirc_end() abandon fills");
    check(k_quirc_count(q) == 0, "noise produces no false QR grid");
  }

  k_quirc_destroy(q);
}

int main(void) {
  test_stack_overflow();
  test_region_cap();
  test_noisy_frame();

  if (failures) {
    fprintf(stderr, "flood fill: %d failure(s)\n", failures);
    return 1;
  }
  printf("flood fill: stack overflow and region cap resilience OK\n");
  return 0;
}
