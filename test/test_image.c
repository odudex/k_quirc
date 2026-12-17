#include "test_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"

static int ends_with(const char *s, const char *suffix) {
  size_t slen = strlen(s);
  size_t suflen = strlen(suffix);
  if (slen < suflen)
    return 0;
  return strcmp(s + slen - suflen, suffix) == 0;
}

uint8_t *test_load_pgm(const char *path, int *w, int *h) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return NULL;

  char magic[3];
  if (fscanf(f, "%2s", magic) != 1 || strcmp(magic, "P5") != 0) {
    fclose(f);
    return NULL;
  }

  /* Skip whitespace and comment lines */
  int c;
  while ((c = fgetc(f)) != EOF) {
    if (c == '#') {
      while ((c = fgetc(f)) != EOF && c != '\n')
        ;
    } else if (c > ' ') {
      ungetc(c, f);
      break;
    }
  }

  int width, height, maxval;
  if (fscanf(f, "%d %d", &width, &height) != 2 || width <= 0 || height <= 0) {
    fclose(f);
    return NULL;
  }
  if (fscanf(f, "%d", &maxval) != 1 || maxval <= 0 || maxval > 255) {
    fclose(f);
    return NULL;
  }
  /* Consume the single whitespace byte after maxval */
  if (fgetc(f) == EOF) {
    fclose(f);
    return NULL;
  }

  size_t size = (size_t)width * (size_t)height;
  uint8_t *pixels = malloc(size);
  if (!pixels) {
    fclose(f);
    return NULL;
  }

  if (fread(pixels, 1, size, f) != size) {
    free(pixels);
    fclose(f);
    return NULL;
  }

  fclose(f);
  *w = width;
  *h = height;
  return pixels;
}

uint8_t *test_load_png(const char *path, int *w, int *h) {
  int channels;
  return stbi_load(path, w, h, &channels, 1);
}

uint8_t *test_load_image(const char *path, int *w, int *h) {
  if (ends_with(path, ".pgm"))
    return test_load_pgm(path, w, h);
  if (ends_with(path, ".png"))
    return test_load_png(path, w, h);
  return NULL;
}

void test_free_image(uint8_t *pixels) { free(pixels); }
