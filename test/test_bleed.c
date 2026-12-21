/*
 * Bleed regression test.
 *
 * A dense code on a bright screen, photographed by an ESP32-P4 camera: the
 * white bleeds into the black modules, the capstone rings look thin and the
 * size estimate lands a version out (89 modules for this version 17 code,
 * 85).  The finder-corner perspective is mis-scaled by the thinned rings and
 * misses the version blocks, while the alignment pattern's thinned rings fail
 * the strict search, which starts from finder edges the bleed has shifted.
 * Every frame then failed data ECC at every threshold the loop tries,
 * although the pixels read fine once size and alignment pattern are right.
 *
 * The capture is held for a few frames in one context, as a scanner would
 * hold on it, and must decode to the full payload by the frame set for it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "k_quirc.h"
#include "test_image.h"

#ifndef BLEED_VECTORS_DIR
#define BLEED_VECTORS_DIR "bleed/vectors"
#endif

static const struct {
  const char *file;
  int version;
  int payload_len;
  int by_frame; /* the latest frame it may first decode on */
} vectors[] = {
    /* The first frame takes both the size check and the lenient alignment
     * search; the size check alone reads it from the second */
    {"screen_v17_bright.png", 17, 500, 1},
};
#define NUM_VECTORS ((int)(sizeof(vectors) / sizeof(vectors[0])))

#define FRAMES 8

/* Frames until the first decode with the expected version and length, or 0 */
static int frames_to_decode(const uint8_t *image, int w, int h, int version,
                            int payload_len) {
  k_quirc_t *q = k_quirc_new();
  int locked = 0;

  if (!q || k_quirc_resize(q, w, h) < 0) {
    k_quirc_destroy(q);
    return -1;
  }
  for (int frame = 1; frame <= FRAMES && !locked; frame++) {
    uint8_t *buf = k_quirc_begin(q, NULL, NULL);
    if (!buf)
      break;
    memcpy(buf, image, (size_t)w * (size_t)h);
    k_quirc_end(q, false);

    int count = k_quirc_count(q);
    for (int i = 0; i < count; i++) {
      k_quirc_result_t result;
      if (k_quirc_decode(q, i, &result) == K_QUIRC_SUCCESS &&
          result.data.version == version &&
          result.data.payload_len == payload_len) {
        locked = frame;
        break;
      }
    }
  }
  k_quirc_destroy(q);
  return locked;
}

int main(int argc, char **argv) {
  const char *dir = (argc > 1) ? argv[1] : BLEED_VECTORS_DIR;
  int failures = 0;

  printf("Captures with bleed, %d frames per run\n\n", FRAMES);
  for (int v = 0; v < NUM_VECTORS; v++) {
    char path[1024];
    int w, h;

    snprintf(path, sizeof(path), "%s/%s", dir, vectors[v].file);
    uint8_t *image = test_load_png(path, &w, &h);
    if (!image) {
      fprintf(stderr, "error: cannot load '%s'\n", path);
      return 1;
    }

    int locked = frames_to_decode(image, w, h, vectors[v].version,
                                  vectors[v].payload_len);
    if (locked > 0 && locked <= vectors[v].by_frame) {
      printf("  %-28s decoded on frame %d\n", vectors[v].file, locked);
    } else if (locked > 0) {
      printf("  %-28s decoded on frame %d, due by frame %d\n", vectors[v].file,
             locked, vectors[v].by_frame);
      failures++;
    } else {
      printf("  %-28s NOT decoded\n", vectors[v].file);
      failures++;
    }
    test_free_image(image);
  }

  if (failures) {
    printf("\nFAIL: %d capture(s) did not decode in time\n", failures);
    return 1;
  }
  printf("\nPASS\n");
  return 0;
}
