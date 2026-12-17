# K-Quirc

A standalone QR code recognition and decoding library optimized for embedded systems. Adapted from [OpenMV](https://github.com/openmv/openmv)'s quirc implementation, itself based on Daniel Beer's [quirc](https://github.com/dlbeer/quirc).

## Features

- QR code versions 1-27 (payloads up to 1,465 bytes, 2,132 alphanumeric characters or 3,517 digits)
- All four ECC levels (L/M/Q/H)
- Numeric, Alphanumeric, Byte, and Kanji data types
- Inverted (light-on-dark) QR codes, when built with `K_QUIRC_INVERTED_RETRY` (off by default)
- Multiple QR codes per image (up to 8)
- Extended Channel Interpretation (ECI) support

### Optimizations over upstream quirc

- **White-level thresholding** -- Otsu's threshold of the centre, scaled by the white level measured per block and interpolated between blocks, handles uneven lighting
- **Adaptive threshold** -- a control loop steers the threshold offset from frame to frame by the finder patterns' own proportions, which show how far binarization has fattened or thinned the ink
- **Span-based flood fill** -- line-based fill with explicit stack avoids recursion; neighbor-row scans resume where they stopped instead of rescanning from the span edge
- **Vectorized binarization** -- the interpolated threshold is held constant over 16-pixel cells, binarized branch-free four pixels per word, or sixteen per instruction by the PIE vector units of the ESP32-P4 and ESP32-S3
- **Word-at-a-time pixel scanning** -- finder-pattern runs and flood-fill spans are scanned 4 bytes per step
- **Incremental perspective mapping** -- grid fitting walks cell centres along lines by additions with a Newton-Raphson reciprocal step (one division per line segment), taking a cell's five samples as integer steps along the map's Jacobian; extraction walks rows the same way (one division per row)
- **ESP32 memory layout** -- large buffers in SPIRAM (cache-aligned), temporary buffers in internal RAM
- **FreeRTOS integration** -- the task yields between the normal and the inverted pass (`K_QUIRC_YIELD`, overridable); a pass itself runs to completion

On non-ESP platforms, memory allocation falls back to standard `malloc`/`free`.

## Usage

### ESP-IDF component

Add as a component in your ESP-IDF project and include the header:

```c
#include "k_quirc.h"
```

### One-shot API

For simple use cases, decode grayscale image data in a single call:

```c
k_quirc_result_t results[4];
int count = k_quirc_decode_grayscale(grayscale_buf, width, height,
                                     results, 4, false);
for (int i = 0; i < count; i++) {
    printf("QR: %.*s\n", results[i].data.payload_len,
           results[i].data.payload);
}
```

### Step-by-step API

For repeated scanning (e.g. camera feed), reuse the decoder instance:

```c
// Create once
k_quirc_t *q = k_quirc_new();
if (!q || k_quirc_resize(q, width, height) < 0) {
    k_quirc_destroy(q);
    return;
}

// Per frame
int w, h;
uint8_t *buf = k_quirc_begin(q, &w, &h);
if (buf) {
    memcpy(buf, frame_data, (size_t)w * (size_t)h);
    k_quirc_end(q, false);  // true to also search inverted codes (needs K_QUIRC_INVERTED_RETRY)

    int count = k_quirc_count(q);
    for (int i = 0; i < count; i++) {
        k_quirc_result_t result;
        if (k_quirc_decode(q, i, &result) == K_QUIRC_SUCCESS) {
            // result.data.payload, result.data.payload_len
            // result.corners[0..3] for position
        }
    }
}

// Cleanup
k_quirc_destroy(q);
```

## Build options

Feature flags are set as compile definitions in `CMakeLists.txt` or your project's build flags:

| Flag | Default | Description |
|------|---------|-------------|
| `K_QUIRC_BILINEAR_THRESHOLD` | Enabled | Threshold follows the local white level, for uneven lighting |
| `K_QUIRC_ADAPTIVE_THRESHOLD` | Enabled | Auto-adjust threshold offset from finder pattern proportions |
| `K_QUIRC_INVERTED_RETRY` | Disabled | Enable `find_inverted` retry for light-on-dark codes (otherwise `find_inverted` is ignored) |
| `K_QUIRC_DEBUG` | Disabled | Expose `k_quirc_get_debug_info()` (thresholded buffer, grids, capstones, offset) |
| `K_QUIRC_THRESHOLD_GRID` | `0` | Blocks per side for the white-level mesh (`0` = derived at 1 per 64 px; `1`-`8` = fixed) |

With `K_QUIRC_INVERTED_RETRY` enabled and `find_inverted` set, frames with no dark-on-light code are searched a second time as their negative. The retry reuses the first pass's binarization (no extra memory or thresholding), but repeats the finder scan on every empty frame. A frame yields one polarity or the other, never both.

## Constraints

- Maximum image size: 1280x1280 pixels
- Maximum QR version: 27 (125x125 modules)
- Maximum payload: 3,519 bytes (`K_QUIRC_MAX_PAYLOAD` less the terminating NUL), which the longest symbol, 3,517 digits, fits
- Up to 8 codes per frame, from up to 32 finder patterns and 252 labelled regions (`QUIRC_MAX_REGIONS`)
- Flood-fill stack: 8,192 entries, 64 KB (`QUIRC_FLOOD_FILL_STACK`); a region too convoluted for it is skipped
- Structured Append and FNC1 symbols are not read: decoding them returns `K_QUIRC_ERROR_UNKNOWN_DATA_TYPE`
- An ECI designator is read only as the first segment of a symbol, where it holds for the whole payload; a symbol with a second one, or with one after any data, returns `K_QUIRC_ERROR_UNKNOWN_DATA_TYPE`

## License

MIT -- see [LICENSE](LICENSE) for full copyright notices.

**Original:** Daniel Beer (2010-2012)
**OpenMV modifications:** Ibrahim Abdelkader, Kwabena W. Agyeman (2013-2021)
