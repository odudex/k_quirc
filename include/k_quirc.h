/*
 * K-Quirc - Standalone QR Code Recognition Library
 * Adapted from OpenMV's quirc implementation for embedded systems
 *
 * Original Copyright (C) 2010-2012 Daniel Beer <dlbeer@gmail.com>
 * OpenMV modifications Copyright (c) 2013-2021 Ibrahim Abdelkader
 * <iabdalkader@openmv.io> OpenMV modifications Copyright (c) 2013-2021 Kwabena
 * W. Agyeman <kwagyeman@openmv.io>
 *
 * This work is licensed under the MIT license, see the file LICENSE for
 * details.
 */

#ifndef K_QUIRC_H
#define K_QUIRC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * K_QUIRC_WARN_UNUSED_RESULT - the compiler warns at any call site that
 * discards this function's return value.
 *
 * Applied to everything that reports failure through its return: the context
 * allocator, the resize, the frame accessor, the decoders. Ignoring any of
 * them means running on a NULL buffer or on a frame that was never sized.
 *
 * NOTE: under GCC a `(void)` cast does NOT suppress this. To ignore a result
 * deliberately, consume it with `if (call()) { }` and say why in a comment.
 */
#if defined(__GNUC__) || defined(__clang__)
#define K_QUIRC_WARN_UNUSED_RESULT __attribute__((__warn_unused_result__))
#else
#define K_QUIRC_WARN_UNUSED_RESULT
#endif

/* Limits on the maximum size of QR-codes and their content (Max Version 27).
 *
 * The payload limit is set by numeric mode, which packs three digits into ten
 * bits: a version 27-L symbol holds 1,465 bytes but 3,517 digits. One more
 * byte is kept for the terminating NUL. */
#define K_QUIRC_MAX_BITMAP 1954  /* ceil(125*125/8) for version 27 */
#define K_QUIRC_MAX_PAYLOAD 3520 /* 3,517 digits and a NUL, rounded up */

/* QR-code ECC types. */
#define K_QUIRC_ECC_LEVEL_M 0
#define K_QUIRC_ECC_LEVEL_L 1
#define K_QUIRC_ECC_LEVEL_H 2
#define K_QUIRC_ECC_LEVEL_Q 3

/* QR-code data types.
 *
 * These are distinct bits, and k_quirc_data_t.data_type is the OR of every
 * segment mode present in the symbol - a QR code may mix modes. Test it with
 * a mask, not equality: `data_type & K_QUIRC_DATA_TYPE_KANJI` is true for any
 * symbol containing a Kanji segment, whereas `data_type == ..._KANJI` only
 * matches a symbol that is Kanji and nothing else. */
#define K_QUIRC_DATA_TYPE_NUMERIC 1
#define K_QUIRC_DATA_TYPE_ALPHA 2
#define K_QUIRC_DATA_TYPE_BYTE 4
#define K_QUIRC_DATA_TYPE_KANJI 8

/* Decoder error codes */
typedef enum {
  K_QUIRC_SUCCESS = 0,
  K_QUIRC_ERROR_INVALID_GRID_SIZE,
  K_QUIRC_ERROR_INVALID_VERSION,
  K_QUIRC_ERROR_FORMAT_ECC,
  K_QUIRC_ERROR_DATA_ECC,
  /* A segment this decoder does not read: Structured Append, FNC1, a reserved
   * mode indicator, or an ECI designator that is not the symbol's only one
   * and ahead of all its data. */
  K_QUIRC_ERROR_UNKNOWN_DATA_TYPE,
  K_QUIRC_ERROR_DATA_OVERFLOW,
  K_QUIRC_ERROR_DATA_UNDERFLOW,
  K_QUIRC_ERROR_ALLOC_FAILED,
  /* An ECC-valid symbol whose decoded content is out of range for its
   * declared mode (e.g. an alphanumeric value with no character mapping, a
   * numeric group above 999, or an ECI designator that is reserved or above
   * 999999). */
  K_QUIRC_ERROR_INVALID_SYMBOL,
} k_quirc_error_t;

/* Point structure for corners */
typedef struct {
  int x;
  int y;
} k_quirc_point_t;

/* This structure holds the decoded QR-code data */
typedef struct {
  int version;
  int ecc_level;
  int mask;
  int data_type;
  uint8_t payload[K_QUIRC_MAX_PAYLOAD];
  int payload_len;
  /* The ECI assignment number the symbol declares (26 is UTF-8), up to
   * 999999; 0 when it declares none.  It holds for the whole payload: a
   * symbol that declares a second one, or one after any data, is not read. */
  uint32_t eci;
} k_quirc_data_t;

/* QR code detection result */
typedef struct {
  k_quirc_point_t corners[4];
  k_quirc_data_t data;
  bool valid;
} k_quirc_result_t;

/* Opaque decoder context */
typedef struct k_quirc k_quirc_t;

/**
 * Create a new QR-code decoder instance.
 * @return Decoder instance or NULL on allocation failure
 */
K_QUIRC_WARN_UNUSED_RESULT k_quirc_t *k_quirc_new(void);

/**
 * Destroy a QR-code decoder instance and free all resources.
 * @param q Decoder instance (can be NULL)
 */
void k_quirc_destroy(k_quirc_t *q);

/**
 * Resize the decoder for a specific image size.
 * Must be called before decoding.
 * Retains the largest allocated image capacity until destruction. Resizing
 * within that capacity does not allocate; the next frame must fill the active
 * width * height bytes returned by k_quirc_begin(). Image contents are not
 * preserved when capacity grows. Changing the size discards the codes found in
 * the last frame: k_quirc_count() is 0 until the next k_quirc_end(). Resizing
 * to the current size does nothing. On failure the existing context is
 * unchanged.
 * @param q Decoder instance
 * @param w Image width
 * @param h Image height
 * @return 0 on success, -1 on invalid dimensions or allocation failure
 */
K_QUIRC_WARN_UNUSED_RESULT int k_quirc_resize(k_quirc_t *q, int w, int h);

/**
 * Begin a new frame - discard prior detections and return the grayscale image
 * buffer. Fill it with width * height bytes before calling k_quirc_end().
 * @param q Decoder instance
 * @param w Optional pointer to receive width (0 on failure)
 * @param h Optional pointer to receive height (0 on failure)
 * @return Pointer to grayscale buffer, or NULL if q is NULL or not resized
 */
K_QUIRC_WARN_UNUSED_RESULT uint8_t *k_quirc_begin(k_quirc_t *q, int *w, int *h);

/**
 * End decoding - process the image and detect QR codes.
 *
 * Inverted (light on dark) codes are only read by a library built with
 * K_QUIRC_INVERTED_RETRY, which is off by default; without it find_inverted
 * is ignored. With it, a frame showing no dark-on-light code is searched once
 * more as its negative, so a frame yields codes of one polarity or the other.
 * @param q Decoder instance
 * @param find_inverted If true, and the library was built with
 * K_QUIRC_INVERTED_RETRY, also look for inverted codes
 */
void k_quirc_end(k_quirc_t *q, bool find_inverted);

/**
 * Get the number of QR codes detected.
 * @param q Decoder instance
 * @return Number of detected QR codes
 */
K_QUIRC_WARN_UNUSED_RESULT int k_quirc_count(const k_quirc_t *q);

/**
 * Decode a specific QR code and populate result.
 * On valid index, result->corners is filled even if decoding fails (with
 * result->valid left false). On success, result->data.payload is NUL-terminated
 * and result->valid is true.
 * @param q Decoder instance
 * @param index QR code index (0 to k_quirc_count()-1)
 * @param result Pointer to result structure to fill
 * @return K_QUIRC_SUCCESS on success, error code otherwise
 */
K_QUIRC_WARN_UNUSED_RESULT k_quirc_error_t
k_quirc_decode(k_quirc_t *q, int index, k_quirc_result_t *result);

/**
 * Get a human-readable error message.
 * @param err Error code
 * @return Error message string
 */
K_QUIRC_WARN_UNUSED_RESULT const char *k_quirc_strerror(k_quirc_error_t err);

/**
 * Convenience function: decode QR codes from a grayscale image in one call.
 * All populated entries results[0..count-1] have valid == true.
 *
 * @param grayscale_data Grayscale image data (8-bit per pixel)
 * @param width Image width
 * @param height Image height
 * @param results Array to store results (caller allocated)
 * @param max_results Maximum number of results to return
 * @param find_inverted If true, also try inverted QR codes; ignored unless
 * the library was built with K_QUIRC_INVERTED_RETRY (see k_quirc_end())
 * @return Number of decoded QR codes (0 on none found, invalid args, or OOM)
 */
K_QUIRC_WARN_UNUSED_RESULT int
k_quirc_decode_grayscale(const uint8_t *grayscale_data, int width, int height,
                         k_quirc_result_t *results, int max_results,
                         bool find_inverted);

/* Debug visualization support */
#ifdef K_QUIRC_DEBUG

#define K_QUIRC_DEBUG_MAX_GRIDS 8
#define K_QUIRC_DEBUG_MAX_CAPSTONES 32

#define K_QUIRC_PIXEL_WHITE 0
#define K_QUIRC_PIXEL_BLACK 1
#define K_QUIRC_PIXEL_REGION 2

typedef struct {
  int x;
  int y;
} k_quirc_debug_point_t;

typedef struct {
  float c[8];
  int grid_size;
} k_quirc_debug_grid_t;

typedef struct {
  const void *pixels;
  int w, h;
  int num_grids;
  k_quirc_debug_grid_t grids[K_QUIRC_DEBUG_MAX_GRIDS];
  int num_capstones;
  k_quirc_debug_point_t capstones[K_QUIRC_DEBUG_MAX_CAPSTONES];
  int threshold_offset;
} k_quirc_debug_info_t;

/**
 * Return debug state from the last frame (thresholded pixels, grids,
 * capstones, and threshold offset). Returns a pointer to static storage
 * overwritten by subsequent calls, or NULL if q is NULL.
 */
const k_quirc_debug_info_t *k_quirc_get_debug_info(const k_quirc_t *q);

#endif /* K_QUIRC_DEBUG */

#endif /* K_QUIRC_H */
