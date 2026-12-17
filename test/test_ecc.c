/*
 * Error-correction tests: BCH(15,5) format ECC and GF(256) Reed-Solomon.
 *
 * Exercises correct_format(), read_format() primary/backup fallback,
 * correct_block(), and codestream_ecc() de-interleaving across single-block
 * and mixed short/long multi-block versions under injected bit/byte errors.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "k_quirc_decode.c"

static int failures;

static void fail(const char *what, const char *fmt, ...) {
  va_list ap;

  fprintf(stderr, "FAIL %s: ", what);
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fprintf(stderr, "\n");
  failures++;
}

static uint8_t gf_mul(uint8_t a, uint8_t b) {
  if (!a || !b)
    return 0;
  return gf256_exp[gf256_log[a] + gf256_log[b]];
}

/* Encode dw data bytes + (bs - dw) RS parity bytes using generator
 * prod_{i=0}^{npar-1} (x - alpha^i), matching ISO/IEC 18004. */
static void rs_encode(uint8_t *block, int bs, int dw) {
  int npar = bs - dw;
  uint8_t gen[MAX_POLY + 1];

  memset(gen, 0, sizeof(gen));
  gen[0] = 1;
  for (int i = 0; i < npar; i++) {
    uint8_t root = gf256_exp[i];
    for (int j = i + 1; j >= 1; j--)
      gen[j] = gen[j - 1] ^ gf_mul(gen[j], root);
    gen[0] = gf_mul(gen[0], root);
  }

  memset(block + dw, 0, (size_t)npar);
  for (int i = 0; i < dw; i++) {
    uint8_t fb = block[i] ^ block[dw];
    memmove(block + dw, block + dw + 1, (size_t)(npar - 1));
    block[bs - 1] = 0;
    if (fb) {
      for (int j = 0; j < npar; j++)
        block[dw + j] ^= gf_mul(gen[npar - 1 - j], fb);
    }
  }
}

static int popcount15(uint16_t v) {
  int n = 0;
  while (v) {
    v &= (uint16_t)(v - 1);
    n++;
  }
  return n;
}

static void test_format_bch(void) {
  /* Every 0, 1, 2, and 3-bit error on every codeword must decode uniquely. */
  for (int idx = 0; idx < 32; idx++) {
    uint16_t cw = format_codewords[idx];
    uint16_t got = cw;
    if (correct_format(&got) != K_QUIRC_SUCCESS || got != cw)
      fail("bch 0-bit", "idx %d: got 0x%04x, want 0x%04x", idx, got, cw);

    for (int b0 = 0; b0 < 15; b0++) {
      got = cw ^ (uint16_t)(1u << b0);
      if (correct_format(&got) != K_QUIRC_SUCCESS || got != cw)
        fail("bch 1-bit", "idx %d bit %d", idx, b0);

      for (int b1 = b0 + 1; b1 < 15; b1++) {
        got = cw ^ (uint16_t)((1u << b0) | (1u << b1));
        if (correct_format(&got) != K_QUIRC_SUCCESS || got != cw)
          fail("bch 2-bit", "idx %d bits %d,%d", idx, b0, b1);

        for (int b2 = b1 + 1; b2 < 15; b2++) {
          got = cw ^ (uint16_t)((1u << b0) | (1u << b1) | (1u << b2));
          if (correct_format(&got) != K_QUIRC_SUCCESS || got != cw)
            fail("bch 3-bit", "idx %d bits %d,%d,%d", idx, b0, b1, b2);
        }
      }
    }
  }

  /* Every 15-bit word at Hamming distance >= 4 from all 32 codewords must fail
   * with K_QUIRC_ERROR_FORMAT_ECC. */
  int uncorrectable = 0;
  for (uint32_t w = 0; w < 32768u; w++) {
    int min_dist = 15;
    for (int i = 0; i < 32; i++) {
      int d = popcount15((uint16_t)(w ^ format_codewords[i]));
      if (d < min_dist)
        min_dist = d;
    }
    if (min_dist >= 4) {
      uint16_t got = (uint16_t)w;
      if (correct_format(&got) != K_QUIRC_ERROR_FORMAT_ECC)
        fail("bch >=4-bit", "word 0x%04x unexpectedly corrected", w);
      uncorrectable++;
    }
  }
  if (uncorrectable == 0)
    fail("bch >=4-bit", "no uncorrectable words tested");
}

static void set_grid_bit(struct quirc_code *code, int x, int y, int val) {
  int p = y * code->size + x;
  if (val)
    code->cell_bitmap[p >> 3] |= (uint8_t)(1u << (p & 7));
  else
    code->cell_bitmap[p >> 3] &= (uint8_t)~(1u << (p & 7));
}

static void write_format_copy(struct quirc_code *code, int which,
                              uint16_t raw_format) {
  if (which) {
    for (int i = 0; i < 7; i++)
      set_grid_bit(code, 8, code->size - 1 - i, (raw_format >> (14 - i)) & 1);
    for (int i = 0; i < 8; i++)
      set_grid_bit(code, code->size - 8 + i, 8, (raw_format >> (7 - i)) & 1);
  } else {
    static const int xs[15] = {8, 8, 8, 8, 8, 8, 8, 8, 7, 5, 4, 3, 2, 1, 0};
    static const int ys[15] = {0, 1, 2, 3, 4, 5, 7, 8, 8, 8, 8, 8, 8, 8, 8};
    for (int i = 14; i >= 0; i--)
      set_grid_bit(code, xs[i], ys[i], (raw_format >> i) & 1);
  }
}

static void test_format_fallback(void) {
  struct quirc_code code;
  struct quirc_data data;
  uint16_t bad = 0;

  /* Pick a word at distance >= 4 from every valid codeword. */
  for (uint32_t w = 0; w < 32768u; w++) {
    int min_dist = 15;
    for (int i = 0; i < 32; i++) {
      int d = popcount15((uint16_t)(w ^ format_codewords[i]));
      if (d < min_dist)
        min_dist = d;
    }
    if (min_dist >= 4) {
      bad = (uint16_t)w;
      break;
    }
  }

  /* Primary format copy uncorrectable, backup copy has 2 bit errors. */
  const int fdata = (K_QUIRC_ECC_LEVEL_Q << 3) | 5;
  const uint16_t good = format_codewords[fdata];
  memset(&code, 0, sizeof(code));
  code.size = 21;
  write_format_copy(&code, 0, bad ^ 0x5412u);
  write_format_copy(&code, 1, (good ^ 0x0014u) ^ 0x5412u);

  memset(&data, 0, sizeof(data));
  if (read_format(&code, &data, 0) != K_QUIRC_ERROR_FORMAT_ECC)
    fail("format copy 0", "expected FORMAT_ECC on corrupted copy 0");
  if (read_format(&code, &data, 1) != K_QUIRC_SUCCESS ||
      data.ecc_level != K_QUIRC_ECC_LEVEL_Q || data.mask != 5)
    fail("format copy 1", "failed to recover backup copy (ecc=%d mask=%d)",
         data.ecc_level, data.mask);
}

static void check_rs_block(const char *name, int bs, int dw) {
  struct quirc_rs_params ecc = {.bs = (uint8_t)bs, .dw = (uint8_t)dw, .ns = 1};
  int npar = bs - dw;
  int max_err = npar / 2;
  uint8_t orig[256], work[256];

  for (int i = 0; i < dw; i++)
    orig[i] = (uint8_t)((i * 37 + 13) & 0xff);
  rs_encode(orig, bs, dw);

  /* 0 errors: syndromes must be zero. */
  uint8_t s[MAX_POLY];
  if (block_syndromes(orig, bs, npar, s))
    fail(name, "non-zero syndrome on clean encoded block");

  memcpy(work, orig, (size_t)bs);
  if (correct_block(work, &ecc) != K_QUIRC_SUCCESS ||
      memcmp(work, orig, (size_t)bs) != 0)
    fail(name, "clean block altered or failed");

  /* 1..max_err byte errors across data and parity positions must recover. */
  for (int nerr = 1; nerr <= max_err; nerr++) {
    memcpy(work, orig, (size_t)bs);
    for (int k = 0; k < nerr; k++) {
      int pos = (k * (bs / nerr) + k) % bs;
      /* Ensure distinct positions */
      while (work[pos] != orig[pos])
        pos = (pos + 1) % bs;
      work[pos] ^= (uint8_t)(0x55 + k * 17);
    }
    k_quirc_error_t err = correct_block(work, &ecc);
    if (err != K_QUIRC_SUCCESS)
      fail(name, "%d errors not corrected: %s", nerr, k_quirc_strerror(err));
    else if (memcmp(work, orig, (size_t)bs) != 0)
      fail(name, "%d errors miscorrected", nerr);
  }

  /* max_err + 1 errors must be rejected (and never miscorrected). */
  if (max_err + 1 <= bs) {
    memcpy(work, orig, (size_t)bs);
    for (int k = 0; k <= max_err; k++)
      work[k] ^= (uint8_t)(0xa1 + k * 7);
    k_quirc_error_t err = correct_block(work, &ecc);
    if (err != K_QUIRC_ERROR_DATA_ECC)
      fail(name, "%d errors returned %s instead of DATA_ECC", max_err + 1,
           k_quirc_strerror(err));
  }
}

/* Test ISO/IEC 18004 multi-block interleaving (short + long blocks) through
 * codestream_ecc(): clean pass, max-budget errors in every block (which leaves
 * none to spare for a long block's extra byte being misread), and over-budget
 * rejection. */
static void check_codestream(const char *name, int version, int ecc_level) {
  const struct quirc_version_info *ver = &quirc_version_db[version];
  const struct quirc_rs_params *sb = &ver->ecc[ecc_level];
  const int lb_count = (ver->data_bytes - sb->bs * sb->ns) / (sb->bs + 1);
  const int bc = sb->ns + lb_count;
  const int num_ec = sb->bs - sb->dw;
  const int max_err = num_ec / 2;
  const int ecc_offset = sb->dw * bc + lb_count;

  static uint8_t blocks[64][256];
  static uint8_t expected_data[QUIRC_MAX_CODEWORDS];
  static struct datastream ds;
  struct quirc_data data;
  int total_data = 0;

  if (bc > 64) {
    fail(name, "block count %d exceeds test buffer", bc);
    return;
  }

  /* Encode every short and long block independently and interleave into raw. */
  memset(&ds, 0, sizeof(ds));
  for (int i = 0; i < bc; i++) {
    int dw = sb->dw + (i >= sb->ns ? 1 : 0);
    int bs = dw + num_ec;
    for (int j = 0; j < dw; j++) {
      blocks[i][j] = (uint8_t)((i * 53 + j * 19 + 7) & 0xff);
      expected_data[total_data++] = blocks[i][j];
    }
    rs_encode(blocks[i], bs, dw);

    for (int j = 0; j < sb->dw; j++)
      ds.raw[j * bc + i] = blocks[i][j];
    if (i >= sb->ns)
      ds.raw[sb->dw * bc + (i - sb->ns)] = blocks[i][sb->dw];
    for (int j = 0; j < num_ec; j++)
      ds.raw[ecc_offset + j * bc + i] = blocks[i][dw + j];
  }

  /* 1. Clean interleaved stream must decode.  A misread byte would be corrected
   * here like any other error, so only step 2 can tell. */
  memset(&data, 0, sizeof(data));
  data.version = version;
  data.ecc_level = ecc_level;
  if (codestream_ecc(&data, &ds) != K_QUIRC_SUCCESS ||
      ds.data_bits != total_data * 8 ||
      memcmp(ds.data, expected_data, (size_t)total_data) != 0)
    fail(name, "clean codestream_ecc failed");

  /* 2. Inject max_err byte errors into EVERY block, all clear of the long
   * blocks' trailing data byte at sb->dw * bc + (i - sb->ns).  If
   * de-interleaving misreads that byte it is one error too many, and the block
   * fails.  An error injected into that same byte would hide the misread. */
  for (int i = 0; i < bc; i++) {
    for (int k = 0; k < max_err; k++) {
      ds.raw[k * bc + i] ^= (uint8_t)(0x31 + k * 13);
    }
  }
  memset(ds.data, 0, sizeof(ds.data));
  if (codestream_ecc(&data, &ds) != K_QUIRC_SUCCESS ||
      memcmp(ds.data, expected_data, (size_t)total_data) != 0)
    fail(name, "max-budget errors (%d/block) not corrected", max_err);

  /* 3. One more error in the last (long) block must fail with DATA_ECC. */
  int last = bc - 1;
  ds.raw[ecc_offset + last] ^= 0xffu;
  if (codestream_ecc(&data, &ds) != K_QUIRC_ERROR_DATA_ECC)
    fail(name, "over-budget errors in last block not rejected");
}

int main(void) {
  test_format_bch();
  test_format_fallback();

  check_rs_block("rs v1-L (bs=26, dw=19)", 26, 19);
  check_rs_block("rs v1-H (bs=26, dw=9)", 26, 9);
  check_rs_block("rs v5-Q short (bs=33, dw=15)", 33, 15);
  check_rs_block("rs v5-Q long (bs=34, dw=16)", 34, 16);
  check_rs_block("rs v25-Q short (bs=54, dw=24)", 54, 24);
  check_rs_block("rs v25-Q long (bs=55, dw=25)", 55, 25);

  check_codestream("codestream v1-M (single block)", 1, K_QUIRC_ECC_LEVEL_M);
  check_codestream("codestream v5-Q (2 short + 2 long)", 5,
                   K_QUIRC_ECC_LEVEL_Q);
  check_codestream("codestream v10-Q (6 short + 2 long)", 10,
                   K_QUIRC_ECC_LEVEL_Q);
  check_codestream("codestream v25-Q (7 short + 22 long)", 25,
                   K_QUIRC_ECC_LEVEL_Q);
  check_codestream("codestream v27-L (8 short + 10 long)", 27,
                   K_QUIRC_ECC_LEVEL_L);

  if (failures) {
    fprintf(stderr, "ecc: %d failure(s)\n", failures);
    return 1;
  }
  printf("ecc: BCH(15,5) and Reed-Solomon OK\n");
  return 0;
}
