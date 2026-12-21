# k_quirc Desktop Tests

Standalone desktop test suite and image harness for `k_quirc` outside ESP-IDF.

## Building and Running

```bash
cd test
cmake -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Targets compile the core sources directly with `K_QUIRC_ADAPTIVE_THRESHOLD` and `K_QUIRC_BILINEAR_THRESHOLD` enabled (unless noted below). No external samples are required for `ctest`.

## Regression Tests

All self-contained tests are registered with CTest (see each `.c` file header for detailed failure-mode notes):

| Target | Coverage |
|--------|----------|
| `k_quirc_api_test` | Null/invalid API inputs, bounds checks, and degenerate perspective fits |
| `k_quirc_version_db_test` | Version 1-27 table invariants against an independent ISO/IEC 18004 oracle |
| `k_quirc_decode_payload_test` | Hand-built bitstreams: alphanumeric/numeric bounds, mixed-mode `data_type` bitmask, ECI designator decoding/placement, Kanji Shift-JIS bands, underflow/overflow, unsupported mode indicators, max-length numeric payload |
| `k_quirc_ecc_test` | BCH(15,5) format ECC (0–3 bit correction, radius >= 4 rejection, backup copy fallback) and GF(256) Reed-Solomon single- and multi-block error correction |
| `k_quirc_alignment_search_test` | Alignment-pattern search bounds on out-of-frame estimates and stack-overflowed regions |
| `k_quirc_threshold_grid_test` | One-block white-level mesh (`K_QUIRC_THRESHOLD_GRID=1`) histogram overflow on 1024x1024 frames |
| `k_quirc_flood_fill_test` | Flood-fill span stack exhaustion (`QUIRC_FLOOD_FILL_STACK=16`) and region-cap resilience |
| `k_quirc_bimodal_test` | Strictly two-level (`{51, light}`) images across `light` levels to verify Otsu plateau midpoint |
| `k_quirc_falloff_test` | Corner-vignetted frames (down to 25% light at the frame corner) over multiple frames |
| `k_quirc_finder_noise_test` | A light dash in every finder ring, across the column, row, or either diagonal through the stone, as one noise pixel of a local threshold leaves it |
| `k_quirc_squeeze_test` | A clean code narrowed, then flattened, to 2.6 to 4.0 pixels a module, as a 45 degree tilt leaves the finders on its far side |
| `k_quirc_bleed_test` | ESP32-P4 captures of dense codes on a bright screen: white bleeds into the modules, the grid size is estimated a version out and the alignment pattern fails the strict search |
| `k_quirc_convergence_test` | Adaptive-threshold loop lock, yield, and hunting over degraded frames (see [convergence/README.md](convergence/README.md)) |
| `k_quirc_multi_qr_test` | Multiple QR codes per frame, up to eight on a tightly packed sheet, out-of-range index checks, and `k_quirc_decode_grayscale()` `max_results` capping |
| `k_quirc_build_configs_test` | Global Otsu fallback (`K_QUIRC_BILINEAR_THRESHOLD` off), `K_QUIRC_ADAPTIVE_THRESHOLD` off, ignored `find_inverted`, and `K_QUIRC_DEBUG` |
| `k_quirc_resize_254_test`, `k_quirc_resize_1024_test` | Capacity reuse, failure atomicity, ROI transitions, and buffer scrubbing for 8-bit shared and 16-bit separate label buffers |
| `k_quirc_inverted_254_test`, `k_quirc_inverted_1024_test` | `K_QUIRC_INVERTED_RETRY` pass on `inverted/vectors/` for both label widths (regenerate committed vectors with `inverted/gen_vectors.py`, requires `qrencode`, Pillow, numpy) |

## Image Harness (`k_quirc_test`)

Runs the decoder over a directory of `.pgm` (binary P5 grayscale) and `.png` (converted to grayscale via `stb_image`) files and reports per-image status and timing:

```bash
./build/k_quirc_test [samples-dir]   # defaults to test/pgm_samples/ (not checked in)
```

Example output:

```text
Sample                        Decoded  Time(ms)  Caps   Grids   Error               Payload
------------------------------------------------------------------------------------------------------------
sample_01.pgm                 YES         4.21  3      1                             https://example.com/...
sample_02.pgm                 NO          3.87  3      1       Format data ECC failure  gs=25 v2 align=YES caps=[0,1,2]
```

| Column | Meaning |
|--------|---------|
| `Caps` | Finder patterns (capstones) detected |
| `Grids` | QR grids formed from capstone grouping |
| `Error` | `no finder patterns`, `no grid formed`, or `k_quirc_strerror()` |
| `Payload` | First 40 bytes of decoded data (or full hex payload when `K_QUIRC_HEX_OUTPUT` is set) |

On decode failure, `k_quirc_test` dumps capstone grouping geometry (if 3+ capstones formed no grid) and sweeps threshold offsets from `-20` to `+20` in steps of 5 to report any offsets that succeed.

## Sanitizers

Build in a separate directory with `-DK_QUIRC_SANITIZE=ON` (enables ASan, UBSan, and `float-cast-overflow`):

```bash
cmake -B build_asan -DK_QUIRC_SANITIZE=ON
cmake --build build_asan
ctest --test-dir build_asan --output-on-failure
```

Keep this separate from `build/` so the synthetic validation suite runs against the faster non-sanitized binary.

## Validation Suite and CI

`validation/` generates synthetic QR images across versions 1-27, ECC levels, modes, scales, and frame sizes and validates decoded payloads through `k_quirc_test`. See [validation/README.md](validation/README.md).

GitHub Actions (`.github/workflows/validate.yml`) runs formatting checks (`./scripts/format.sh check`), desktop tests (plain and sanitized), a narrow sanitized image sweep, and the full validation matrix on pushes to `master` and pull requests.
