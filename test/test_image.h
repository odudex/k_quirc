/*
 * Shared grayscale PNG/PGM image loader for desktop tests.
 */
#ifndef K_QUIRC_TEST_IMAGE_H
#define K_QUIRC_TEST_IMAGE_H

#include <stdint.h>

/* Load a binary P5 PGM or PNG image as 8-bit grayscale.
 * Returns a heap buffer (free with test_free_image) or NULL on failure. */
uint8_t *test_load_pgm(const char *path, int *w, int *h);
uint8_t *test_load_png(const char *path, int *w, int *h);
uint8_t *test_load_image(const char *path, int *w, int *h);
void test_free_image(uint8_t *pixels);

#endif /* K_QUIRC_TEST_IMAGE_H */
