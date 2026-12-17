# QR Decode Validation Suite

Automated synthetic regression suite for `k_quirc`. Generates clean QR test images across a configurable matrix of versions, ECC levels, encoding modes, scales, and frame sizes, decodes them with `k_quirc_test`, and checks the decoded payloads against expected data.

## How It Works

1. **Image generation**: `qrencode` renders each QR code with a 4-module quiet zone; Pillow centers it on a mid-gray (`128`) square frame so the decoder must locate the code within a surround. Combinations that exceed the frame (or yield computed PPM < 2) are skipped.
2. **Payloads**: Deterministic per-case random payloads seeded via `hashlib.md5` with lengths from 10% to 100% of ISO 18004 capacity, capped at `K_QUIRC_MAX_PAYLOAD - 1` (3,519 bytes; the longest v1-27 symbol is 3,517 digits at 27-L). Byte mode covers `0x00-0xFF` including NUL bytes.
3. **Rendering modes**:
   - **Fixed PPM** (`--ppm`): tests explicit pixels-per-module scales across versions that fit the frame.
   - **Fill percentage** (`--fill`): computes PPM so the QR occupies a target fraction of the frame (e.g., 90%), exercising per-version scale points between the fixed PPM values.
4. **Verification**: `k_quirc_test` is run with `K_QUIRC_HEX_OUTPUT=1` and prints up to 40 hex-encoded payload bytes (`PAYLOAD_DISPLAY_LEN`). The script compares each decoded hex prefix against the expected payload.

## Known Failures

[`known_failures.txt`](known_failures.txt) holds base filename patterns (e.g., `v01_L_numeric_ppm03_320x320`, matching all `_rN.png` iterations) for accepted boundary-condition failures. There are currently **no active known failures**.

| Status | Meaning |
|--------|---------|
| `passed` | Decoded with matching payload |
| `expected_failure` | Failed, listed in `known_failures.txt` (or only some iterations of a known failure passed) |
| `unexpected_failure` | Failed and not listed — **regression** (causes exit code `1`) |
| `newly_passing` | Listed in `known_failures.txt` and all iterations passed — remove from the file once stable |

## Usage

### Prerequisites

```bash
apt install qrencode          # QR generator CLI
pip install -r test/validation/requirements.txt   # Pillow
# cmake + gcc or clang to build k_quirc_test
```

### Running

```bash
# Build the test harness once (from repo root)
cd test && cmake -B build && cmake --build build && cd ..

# Full default matrix (versions 1-27, all ECC/modes, fixed PPM + 90% fill, 3 iterations)
python3 test/validation/run_validation.py --binary test/build/k_quirc_test

# Quick smoke test
python3 test/validation/run_validation.py --versions 1 --ecc L --modes numeric \
    --ppm 5 --frames 320 --iterations 1 --binary test/build/k_quirc_test

# Machine-readable JSON summary
python3 test/validation/run_validation.py --json --binary test/build/k_quirc_test > results.json
```

### CLI Options

| Option | Default | Description |
|--------|---------|-------------|
| `--versions RANGE` | `1-27` | QR version or range (e.g., `5`, `1-10`) |
| `--ecc LEVELS` | `L,M,Q,H` | Comma-separated ECC levels |
| `--modes MODES` | `numeric,alphanumeric,byte` | Comma-separated encoding modes |
| `--ppm VALUES` | `3,5,8,13,20` | Comma-separated fixed PPM values |
| `--fill PERCENTAGES` | `90` | Comma-separated frame fill percentages |
| `--frames SIZES` | `320,480,640` | Comma-separated square frame dimensions (px) |
| `--iterations N` | `3` | Random payloads per configuration |
| `--binary PATH` | *(auto-build)* | Pre-built `k_quirc_test` binary |
| `--build-dir NAME` | `build_ci` | Build directory under `test/` when auto-building |
| `--json` | off | Print JSON summary to stdout |
| `--csv-path PATH` | `validation-results.csv` | Per-case CSV output path |
| `--failures-dir DIR` | `test/validation/failures/` | Directory where regression PNGs are saved |
| `--known-failures PATH` | `test/validation/known_failures.txt` | Known-failures pattern file |
| `--k-quirc-dir DIR` | *(auto-detect)* | `k_quirc` repository root |

## Outputs and CI

- **stderr**: human-readable summary, newly passing entries, and regressions.
- **CSV**: one row per test case (`version`, `ecc`, `mode`, `render`, `fill_pct`, `ppm`, `frame`, `iteration`, `filename`, `decoded`, `payload_valid`, `status`, `time_ms`, `caps`, `grids`, `error`).
- **JSON** (`--json`): matrix parameters, summary counts, and lists of regressions, expected failures, newly passing cases, and skipped combinations.

`.github/workflows/validate.yml` runs the full default matrix on pushes to `master`, pull requests, and manual `workflow_dispatch` (with customizable inputs).
