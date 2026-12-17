# Adaptive Threshold Convergence Test

Tests the multi-frame dynamics of `K_QUIRC_ADAPTIVE_THRESHOLD`. Because the loop measures frame N and corrects frame N+1, single-frame tests on sharp images cannot observe it (a sharp code decodes at every offset the loop can reach, `-70` to `+70`).

`k_quirc_convergence_test` feeds each degraded vector repeatedly through a single long-lived context (40 frames, last 15 measured as steady state) from four starting offsets (`-20, 0, +10, +20`), allowing one decode attempt per frame.

The committed 10-vector set cannot be passed by any fixed offset: the defocused vectors need progressively higher offsets (up to `+30`), while of the two heavy-ink vectors one stops decoding above `-10` and the other decodes only intermittently beyond that, up to `+19` (best constant offset scores 8/10).

## Metrics

| Column | Meaning |
|--------|---------|
| `Lock` | Worst-case first decoding frame across start offsets (`-` if any start never decoded) |
| `Yield` | Decode rate over the final 15 steady-state frames |
| `Settled` | Final offset (or range if starts did not converge to one value) |
| `Hunt` | Runs whose offset reversed direction during the steady window (must stay `0`) |
| `Moving` | Runs whose offset still changed on the final frame |

## Running

```bash
cd test && cmake -B build && cmake --build build
./build/k_quirc_convergence_test
./build/k_quirc_convergence_test --verbose                      # offset trajectories
./build/k_quirc_convergence_test --min-lock 10 --min-yield 100  # enforce thresholds
./build/k_quirc_convergence_test --dir pgm_samples              # real captures
```

Without `--min-lock`/`--min-yield`, the binary reports metrics and exits `0`. CTest runs it with `--min-lock 10 --min-yield 100`.

For the integrating-controller stability analysis and gain/deadband constants, see `src/k_quirc_internal.h`.

## Regenerating the Vectors

Vectors in `vectors/` are committed so building and running the C test requires no Python. Edit `CASES` in `gen_vectors.py` and re-run it (`qrencode`, Pillow, and numpy required).

`degrade.py` applies a physically ordered camera model:

```text
scene -> linearize -> ink spread -> perspective -> defocus -> motion blur
      -> illumination -> exposure gain -> highlight clip -> gamma encode
      -> flare/range -> sensor noise
```

**Geometry and optics must act on linear light.** Blurring or resampling gamma-encoded pixels inverts the sign of edge distortion (black grows, δ = +0.17, where a real camera erodes it, δ = −0.14) and tunes the controller backwards. Defocus is specified in pixels (fixed by the lens, so its impact scales up as PPM shrinks), and sensor noise is included so limit cycling is exposed.

Vector parameters are calibrated to match finder-area fractions measured on real camera captures (δ is the implied black dilation in modules):

| Condition | Outer ring | White ring | Stone | δ |
|-----------|------------|------------|-------|---|
| Ideal / sharp control | 0.490 | 0.327 | 0.184 | +0.000 |
| Real camera captures | 0.379 | 0.445 | 0.177 | −0.142 |
| Defocused + tilted vectors | 0.358 | 0.456 | 0.179 | −0.156 |
| Heavy-ink vectors | 0.618 | 0.133 | 0.250 | +0.256 |
