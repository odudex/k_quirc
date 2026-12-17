/*
 * K-Quirc Decode Module
 * Reed-Solomon error correction and QR code payload decoding
 */

#include "k_quirc_internal.h"

#define TAG "k_quirc"

#define MAX_POLY 64

/*
 * Galois field GF(2^8) tables for Reed-Solomon (primitive polynomial 0x11d).
 *
 * gf256_exp is doubled (0..509) so log sums in 0..509 need no modulo or branch,
 * and padded with 66 zeros (510..575) so gf256_log[0] = 510 evaluates
 * gf256_exp[gf256_log[0] + i] == 0 branchlessly in block_syndromes().
 */
static const uint8_t gf256_exp[576] = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1d, 0x3a, 0x74, 0xe8,
    0xcd, 0x87, 0x13, 0x26, 0x4c, 0x98, 0x2d, 0x5a, 0xb4, 0x75, 0xea, 0xc9,
    0x8f, 0x03, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xc0, 0x9d, 0x27, 0x4e, 0x9c,
    0x25, 0x4a, 0x94, 0x35, 0x6a, 0xd4, 0xb5, 0x77, 0xee, 0xc1, 0x9f, 0x23,
    0x46, 0x8c, 0x05, 0x0a, 0x14, 0x28, 0x50, 0xa0, 0x5d, 0xba, 0x69, 0xd2,
    0xb9, 0x6f, 0xde, 0xa1, 0x5f, 0xbe, 0x61, 0xc2, 0x99, 0x2f, 0x5e, 0xbc,
    0x65, 0xca, 0x89, 0x0f, 0x1e, 0x3c, 0x78, 0xf0, 0xfd, 0xe7, 0xd3, 0xbb,
    0x6b, 0xd6, 0xb1, 0x7f, 0xfe, 0xe1, 0xdf, 0xa3, 0x5b, 0xb6, 0x71, 0xe2,
    0xd9, 0xaf, 0x43, 0x86, 0x11, 0x22, 0x44, 0x88, 0x0d, 0x1a, 0x34, 0x68,
    0xd0, 0xbd, 0x67, 0xce, 0x81, 0x1f, 0x3e, 0x7c, 0xf8, 0xed, 0xc7, 0x93,
    0x3b, 0x76, 0xec, 0xc5, 0x97, 0x33, 0x66, 0xcc, 0x85, 0x17, 0x2e, 0x5c,
    0xb8, 0x6d, 0xda, 0xa9, 0x4f, 0x9e, 0x21, 0x42, 0x84, 0x15, 0x2a, 0x54,
    0xa8, 0x4d, 0x9a, 0x29, 0x52, 0xa4, 0x55, 0xaa, 0x49, 0x92, 0x39, 0x72,
    0xe4, 0xd5, 0xb7, 0x73, 0xe6, 0xd1, 0xbf, 0x63, 0xc6, 0x91, 0x3f, 0x7e,
    0xfc, 0xe5, 0xd7, 0xb3, 0x7b, 0xf6, 0xf1, 0xff, 0xe3, 0xdb, 0xab, 0x4b,
    0x96, 0x31, 0x62, 0xc4, 0x95, 0x37, 0x6e, 0xdc, 0xa5, 0x57, 0xae, 0x41,
    0x82, 0x19, 0x32, 0x64, 0xc8, 0x8d, 0x07, 0x0e, 0x1c, 0x38, 0x70, 0xe0,
    0xdd, 0xa7, 0x53, 0xa6, 0x51, 0xa2, 0x59, 0xb2, 0x79, 0xf2, 0xf9, 0xef,
    0xc3, 0x9b, 0x2b, 0x56, 0xac, 0x45, 0x8a, 0x09, 0x12, 0x24, 0x48, 0x90,
    0x3d, 0x7a, 0xf4, 0xf5, 0xf7, 0xf3, 0xfb, 0xeb, 0xcb, 0x8b, 0x0b, 0x16,
    0x2c, 0x58, 0xb0, 0x7d, 0xfa, 0xe9, 0xcf, 0x83, 0x1b, 0x36, 0x6c, 0xd8,
    0xad, 0x47, 0x8e,
    /* Second copy: indices 255..509 */
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1d, 0x3a, 0x74, 0xe8,
    0xcd, 0x87, 0x13, 0x26, 0x4c, 0x98, 0x2d, 0x5a, 0xb4, 0x75, 0xea, 0xc9,
    0x8f, 0x03, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xc0, 0x9d, 0x27, 0x4e, 0x9c,
    0x25, 0x4a, 0x94, 0x35, 0x6a, 0xd4, 0xb5, 0x77, 0xee, 0xc1, 0x9f, 0x23,
    0x46, 0x8c, 0x05, 0x0a, 0x14, 0x28, 0x50, 0xa0, 0x5d, 0xba, 0x69, 0xd2,
    0xb9, 0x6f, 0xde, 0xa1, 0x5f, 0xbe, 0x61, 0xc2, 0x99, 0x2f, 0x5e, 0xbc,
    0x65, 0xca, 0x89, 0x0f, 0x1e, 0x3c, 0x78, 0xf0, 0xfd, 0xe7, 0xd3, 0xbb,
    0x6b, 0xd6, 0xb1, 0x7f, 0xfe, 0xe1, 0xdf, 0xa3, 0x5b, 0xb6, 0x71, 0xe2,
    0xd9, 0xaf, 0x43, 0x86, 0x11, 0x22, 0x44, 0x88, 0x0d, 0x1a, 0x34, 0x68,
    0xd0, 0xbd, 0x67, 0xce, 0x81, 0x1f, 0x3e, 0x7c, 0xf8, 0xed, 0xc7, 0x93,
    0x3b, 0x76, 0xec, 0xc5, 0x97, 0x33, 0x66, 0xcc, 0x85, 0x17, 0x2e, 0x5c,
    0xb8, 0x6d, 0xda, 0xa9, 0x4f, 0x9e, 0x21, 0x42, 0x84, 0x15, 0x2a, 0x54,
    0xa8, 0x4d, 0x9a, 0x29, 0x52, 0xa4, 0x55, 0xaa, 0x49, 0x92, 0x39, 0x72,
    0xe4, 0xd5, 0xb7, 0x73, 0xe6, 0xd1, 0xbf, 0x63, 0xc6, 0x91, 0x3f, 0x7e,
    0xfc, 0xe5, 0xd7, 0xb3, 0x7b, 0xf6, 0xf1, 0xff, 0xe3, 0xdb, 0xab, 0x4b,
    0x96, 0x31, 0x62, 0xc4, 0x95, 0x37, 0x6e, 0xdc, 0xa5, 0x57, 0xae, 0x41,
    0x82, 0x19, 0x32, 0x64, 0xc8, 0x8d, 0x07, 0x0e, 0x1c, 0x38, 0x70, 0xe0,
    0xdd, 0xa7, 0x53, 0xa6, 0x51, 0xa2, 0x59, 0xb2, 0x79, 0xf2, 0xf9, 0xef,
    0xc3, 0x9b, 0x2b, 0x56, 0xac, 0x45, 0x8a, 0x09, 0x12, 0x24, 0x48, 0x90,
    0x3d, 0x7a, 0xf4, 0xf5, 0xf7, 0xf3, 0xfb, 0xeb, 0xcb, 0x8b, 0x0b, 0x16,
    0x2c, 0x58, 0xb0, 0x7d, 0xfa, 0xe9, 0xcf, 0x83, 0x1b, 0x36, 0x6c, 0xd8,
    0xad, 0x47, 0x8e,
    /* Zero sentinel zone: indices 510..575 (automatically zero-initialized) */
    0};

/* gf256_log[1..255] in 0..254; gf256_log[0] = 510 (sentinel for zero). */
static const uint16_t gf256_log[256] = {
    510,  0x00, 0x01, 0x19, 0x02, 0x32, 0x1a, 0xc6, 0x03, 0xdf, 0x33, 0xee,
    0x1b, 0x68, 0xc7, 0x4b, 0x04, 0x64, 0xe0, 0x0e, 0x34, 0x8d, 0xef, 0x81,
    0x1c, 0xc1, 0x69, 0xf8, 0xc8, 0x08, 0x4c, 0x71, 0x05, 0x8a, 0x65, 0x2f,
    0xe1, 0x24, 0x0f, 0x21, 0x35, 0x93, 0x8e, 0xda, 0xf0, 0x12, 0x82, 0x45,
    0x1d, 0xb5, 0xc2, 0x7d, 0x6a, 0x27, 0xf9, 0xb9, 0xc9, 0x9a, 0x09, 0x78,
    0x4d, 0xe4, 0x72, 0xa6, 0x06, 0xbf, 0x8b, 0x62, 0x66, 0xdd, 0x30, 0xfd,
    0xe2, 0x98, 0x25, 0xb3, 0x10, 0x91, 0x22, 0x88, 0x36, 0xd0, 0x94, 0xce,
    0x8f, 0x96, 0xdb, 0xbd, 0xf1, 0xd2, 0x13, 0x5c, 0x83, 0x38, 0x46, 0x40,
    0x1e, 0x42, 0xb6, 0xa3, 0xc3, 0x48, 0x7e, 0x6e, 0x6b, 0x3a, 0x28, 0x54,
    0xfa, 0x85, 0xba, 0x3d, 0xca, 0x5e, 0x9b, 0x9f, 0x0a, 0x15, 0x79, 0x2b,
    0x4e, 0xd4, 0xe5, 0xac, 0x73, 0xf3, 0xa7, 0x57, 0x07, 0x70, 0xc0, 0xf7,
    0x8c, 0x80, 0x63, 0x0d, 0x67, 0x4a, 0xde, 0xed, 0x31, 0xc5, 0xfe, 0x18,
    0xe3, 0xa5, 0x99, 0x77, 0x26, 0xb8, 0xb4, 0x7c, 0x11, 0x44, 0x92, 0xd9,
    0x23, 0x20, 0x89, 0x2e, 0x37, 0x3f, 0xd1, 0x5b, 0x95, 0xbc, 0xcf, 0xcd,
    0x90, 0x87, 0x97, 0xb2, 0xdc, 0xfc, 0xbe, 0x61, 0xf2, 0x56, 0xd3, 0xab,
    0x14, 0x2a, 0x5d, 0x9e, 0x84, 0x3c, 0x39, 0x53, 0x47, 0x6d, 0x41, 0xa2,
    0x1f, 0x2d, 0x43, 0xd8, 0xb7, 0x7b, 0xa4, 0x76, 0xc4, 0x17, 0x49, 0xec,
    0x7f, 0x0c, 0x6f, 0xf6, 0x6c, 0xa1, 0x3b, 0x52, 0x29, 0x9d, 0x55, 0xaa,
    0xfb, 0x60, 0x86, 0xb1, 0xbb, 0xcc, 0x3e, 0x5a, 0xcb, 0x59, 0x5f, 0xb0,
    0x9c, 0xa9, 0xa0, 0x51, 0x0b, 0xf5, 0x16, 0xeb, 0x7a, 0x75, 0x2c, 0xd7,
    0x4f, 0xae, 0xd5, 0xe9, 0xe6, 0xe7, 0xad, 0xe8, 0x74, 0xd6, 0xf4, 0xea,
    0xa8, 0x50, 0x58, 0xaf};

/*
 * Polynomial operations for Reed-Solomon over GF(2^8)
 */
ALWAYS_INLINE void poly_add(uint8_t *dst, const uint8_t *src, uint8_t c,
                            int shift, int len) {
  if (!c)
    return;

  int log_c = gf256_log[c];
  int start = shift < 0 ? -shift : 0;
  int end = len;
  if (end + shift > MAX_POLY)
    end = MAX_POLY - shift;

  for (int i = start; i < end; i++) {
    uint8_t v = src[i];
    if (v)
      dst[i + shift] ^= gf256_exp[gf256_log[v] + log_c];
  }
}

/* Horner's rule over GF(2^8), using doubled gf256_exp (no modulo or branch). */
ALWAYS_INLINE uint8_t poly_eval(const uint8_t *s, uint8_t x, int len) {
  if (!x)
    return s[0];

  int log_x = gf256_log[x];
  uint8_t sum = 0;

  for (int i = len - 1; i >= 0; i--) {
    if (sum)
      sum = gf256_exp[gf256_log[sum] + log_x];
    sum ^= s[i];
  }

  return sum;
}

static int berlekamp_massey(const uint8_t *s, int N, uint8_t *sigma) {
  uint8_t C[MAX_POLY];
  uint8_t B[MAX_POLY];
  int L = 0;
  int m = 1;
  uint8_t b = 1;

  memset(B, 0, (size_t)N);
  memset(C, 0, (size_t)N);
  B[0] = 1;
  C[0] = 1;

  for (int n = 0; n < N; n++) {
    uint8_t d = s[n];

    for (int i = 1; i <= L; i++) {
      uint8_t ci = C[i];
      uint8_t sn = s[n - i];
      if (ci && sn)
        d ^= gf256_exp[gf256_log[ci] + gf256_log[sn]];
    }

    if (!d) {
      m++;
      continue;
    }

    uint8_t mult = gf256_exp[255 - gf256_log[b] + gf256_log[d]];

    if (L * 2 <= n) {
      uint8_t T[MAX_POLY];

      memcpy(T, C, (size_t)N);
      poly_add(C, B, mult, m, N);
      memcpy(B, T, (size_t)N);
      L = n + 1 - L;
      b = d;
      m = 1;
    } else {
      poly_add(C, B, mult, m, N);
      m++;
    }
  }

  memcpy(sigma, C, (size_t)N);
  return L;
}

HOT_FUNC
static int block_syndromes(const uint8_t *data, int bs, int npar, uint8_t *s) {
  uint8_t nonzero = 0;
  int i = 0;

  /* i == 0 evaluates at alpha^0 = 1: pure XOR of the codeword bytes. */
  if (npar >= 4) {
    uint8_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for (int j = 0; j < bs; j++) {
      uint8_t d = data[j];
      s0 ^= d;
      s1 = gf256_exp[gf256_log[s1] + 1] ^ d;
      s2 = gf256_exp[gf256_log[s2] + 2] ^ d;
      s3 = gf256_exp[gf256_log[s3] + 3] ^ d;
    }
    s[0] = s0;
    s[1] = s1;
    s[2] = s2;
    s[3] = s3;
    nonzero |= s0 | s1 | s2 | s3;
    i = 4;
  }

  /* Four syndromes per pass over data[] cuts loads 4x and hides latency. */
  for (; i + 4 <= npar; i += 4) {
    uint8_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    const uint8_t *e0 = gf256_exp + i;
    const uint8_t *e1 = gf256_exp + i + 1;
    const uint8_t *e2 = gf256_exp + i + 2;
    const uint8_t *e3 = gf256_exp + i + 3;

    for (int j = 0; j < bs; j++) {
      uint8_t d = data[j];
      s0 = e0[gf256_log[s0]] ^ d;
      s1 = e1[gf256_log[s1]] ^ d;
      s2 = e2[gf256_log[s2]] ^ d;
      s3 = e3[gf256_log[s3]] ^ d;
    }
    s[i] = s0;
    s[i + 1] = s1;
    s[i + 2] = s2;
    s[i + 3] = s3;
    nonzero |= s0 | s1 | s2 | s3;
  }

  for (; i < npar; i++) {
    uint8_t sum = 0;
    const uint8_t *ei = gf256_exp + i;
    for (int j = 0; j < bs; j++)
      sum = ei[gf256_log[sum]] ^ data[j];
    s[i] = sum;
    nonzero |= sum;
  }

  return nonzero != 0;
}

static void eloc_poly(uint8_t *omega, const uint8_t *s, const uint8_t *sigma,
                      int terms, int npar) {
  memset(omega, 0, (size_t)npar);

  for (int i = 0; i < terms; i++) {
    const uint8_t a = sigma[i];
    if (!a)
      continue;
    const int log_a = gf256_log[a];
    const int limit = npar - i;

    for (int j = 0; j < limit; j++) {
      const uint8_t b = s[j + 1];
      if (b)
        omega[i + j] ^= gf256_exp[log_a + gf256_log[b]];
    }
  }
}

HOT_FUNC
static k_quirc_error_t correct_block(uint8_t *data,
                                     const struct quirc_rs_params *ecc) {
  int npar = ecc->bs - ecc->dw;
  uint8_t s[MAX_POLY];
  uint8_t sigma[MAX_POLY];
  uint8_t omega[MAX_POLY];

  if (!block_syndromes(data, ecc->bs, npar, s))
    return K_QUIRC_SUCCESS;

  berlekamp_massey(s, npar, sigma);

  /* The locator's degree is the number of errors.  A code with npar parity
   * bytes corrects at most npar / 2 errors, so anything larger (or 0) cannot
   * be corrected and skips omega, Chien search and verification. */
  int terms = npar;
  while (terms > 1 && !sigma[terms - 1])
    terms--;
  int deg = terms - 1;
  if (deg == 0 || deg > npar / 2)
    return K_QUIRC_ERROR_DATA_ECC;

  /* Compact non-zero terms of sigma (k >= 1) for incremental Chien search:
   * each step i -> i+1 multiplies term k by alpha^-k, i.e. adds (255 - k) to
   * its log and does a single exp lookup (no log lookup inside the loop). */
  uint16_t ch_exp[MAX_POLY];
  uint8_t ch_step[MAX_POLY];
  int ch_n = 0;
  for (int k = 1; k < terms; k++) {
    if (sigma[k]) {
      ch_exp[ch_n] = gf256_log[sigma[k]];
      ch_step[ch_n] = (uint8_t)(255 - k);
      ch_n++;
    }
  }

  /* Find all error positions first; if fewer than `deg` roots lie in the
   * codeword, the block is uncorrectable and we skip omega + Forney. */
  uint8_t err_pos[MAX_POLY];
  int found = 0;
  const uint8_t sigma0 = sigma[0];

  for (int i = 0; i < ecc->bs; i++) {
    uint8_t sum = sigma0;
    for (int t = 0; t < ch_n; t++) {
      uint16_t e = ch_exp[t];
      sum ^= gf256_exp[e];
      e += ch_step[t];
      if (e >= 255)
        e -= 255;
      ch_exp[t] = e;
    }
    if (!sum) {
      err_pos[found++] = (uint8_t)i;
      if (found == deg)
        break;
    }
  }

  if (found != deg)
    return K_QUIRC_ERROR_DATA_ECC;

  uint8_t sigma_deriv[MAX_POLY];
  int sd_terms = (terms > 1) ? terms - 1 : 1;
  memset(sigma_deriv, 0, (size_t)sd_terms);
  for (int i = 0; i + 1 < terms; i += 2)
    sigma_deriv[i] = sigma[i + 1];

  int om_len = npar - 1;
  eloc_poly(omega, s, sigma, terms, om_len);
  while (om_len > 1 && !omega[om_len - 1])
    om_len--;

  for (int k = 0; k < found; k++) {
    int i = err_pos[k];
    uint8_t xinv = gf256_exp[255 - i];
    uint8_t sd_x = poly_eval(sigma_deriv, xinv, sd_terms);
    uint8_t omega_x = poly_eval(omega, xinv, om_len);
    if (sd_x && omega_x) {
      uint8_t error = gf256_exp[255 - gf256_log[sd_x] + gf256_log[omega_x]];
      data[ecc->bs - i - 1] ^= error;
    }
  }

  if (block_syndromes(data, ecc->bs, npar, s))
    return K_QUIRC_ERROR_DATA_ECC;

  return K_QUIRC_SUCCESS;
}

/*
 * Format correction: BCH(15, 5) has minimum Hamming distance 7, so nearest-
 * neighbor decoding within distance <= 3 over all 32 valid codewords is exact.
 */
static const uint16_t format_codewords[32] = {
    0x0000, 0x0537, 0x0a6e, 0x0f59, 0x11eb, 0x14dc, 0x1b85, 0x1eb2,
    0x23d6, 0x26e1, 0x29b8, 0x2c8f, 0x323d, 0x370a, 0x3853, 0x3d64,
    0x429b, 0x47ac, 0x48f5, 0x4dc2, 0x5370, 0x5647, 0x591e, 0x5c29,
    0x614d, 0x647a, 0x6b23, 0x6e14, 0x70a6, 0x7591, 0x7ac8, 0x7fff,
};

static k_quirc_error_t correct_format(uint16_t *f_ret) {
  uint16_t u = *f_ret & 0x7fffu;
  int best_idx = -1;
  int best_dist = 4;

  for (int i = 0; i < 32; i++) {
    uint16_t diff = u ^ format_codewords[i];
    if (!diff) {
      *f_ret = format_codewords[i];
      return K_QUIRC_SUCCESS;
    }
    int dist = 0;
    while (diff && dist < best_dist) {
      diff &= diff - 1;
      dist++;
    }
    if (!diff && dist < best_dist) {
      best_dist = dist;
      best_idx = i;
    }
  }

  if (best_idx < 0)
    return K_QUIRC_ERROR_FORMAT_ECC;

  *f_ret = format_codewords[best_idx];
  return K_QUIRC_SUCCESS;
}

static inline int grid_bit(const struct quirc_code *code, int x, int y) {
  int p = y * code->size + x;
  return (code->cell_bitmap[p >> 3] >> (p & 7)) & 1;
}

static k_quirc_error_t read_format(const struct quirc_code *code,
                                   struct quirc_data *data, int which) {
  uint16_t format = 0;
  uint16_t fdata;
  k_quirc_error_t err;

  if (which) {
    for (int i = 0; i < 7; i++)
      format = (format << 1) | grid_bit(code, 8, code->size - 1 - i);
    for (int i = 0; i < 8; i++)
      format = (format << 1) | grid_bit(code, code->size - 8 + i, 8);
  } else {
    static const int xs[15] = {8, 8, 8, 8, 8, 8, 8, 8, 7, 5, 4, 3, 2, 1, 0};
    static const int ys[15] = {0, 1, 2, 3, 4, 5, 7, 8, 8, 8, 8, 8, 8, 8, 8};

    for (int i = 14; i >= 0; i--)
      format = (format << 1) | grid_bit(code, xs[i], ys[i]);
  }

  format ^= 0x5412;

  err = correct_format(&format);
  if (err)
    return err;

  fdata = format >> 10;
  data->ecc_level = fdata >> 3;
  data->mask = fdata & 7;

  return K_QUIRC_SUCCESS;
}

static int mask_bit(int mask, int i, int j) {
  switch (mask) {
  case 0:
    return !((i + j) % 2);
  case 1:
    return !(i % 2);
  case 2:
    return !(j % 3);
  case 3:
    return !((i + j) % 3);
  case 4:
    return !(((i / 2) + (j / 3)) % 2);
  case 5:
    return !((i * j) % 2 + (i * j) % 3);
  case 6:
    return !(((i * j) % 2 + (i * j) % 3) % 2);
  case 7:
    return !(((i * j) % 3 + (i + j) % 2) % 2);
  }

  return 0;
}

/* All eight mask predicates are periodic in i and j with a period dividing
 * 12 (they only use i%2, i%3, (i/2)%2, (j/3)%2 and products thereof), so a
 * 12x12 lookup table built once per decode replaces the per-bit divisions. */
static void build_mask_table(int mask, uint8_t tab[12][12]) {
  for (int i = 0; i < 12; i++)
    for (int j = 0; j < 12; j++)
      tab[i][j] = (uint8_t)mask_bit(mask, i, j);
}

static void reserve_rect(uint8_t *bitmap, int size, int x0, int y0, int rw,
                         int rh) {
  for (int y = y0; y < y0 + rh; y++) {
    int bit = y * size + x0;
    for (int x = 0; x < rw; x++, bit++)
      bitmap[bit >> 3] |= (1 << (bit & 7));
  }
}

static void build_reserved_bitmap(int version, int size, uint8_t *bitmap) {
  memset(bitmap, 0, (size * size + 7) >> 3);
  const struct quirc_version_info *ver = &quirc_version_db[version];

  /* Finder patterns + format info areas */
  reserve_rect(bitmap, size, 0, 0, 9, 9);
  reserve_rect(bitmap, size, size - 8, 0, 8, 9);
  reserve_rect(bitmap, size, 0, size - 8, 9, 8);

  /* Timing patterns */
  reserve_rect(bitmap, size, 6, 0, 1, size);
  reserve_rect(bitmap, size, 0, 6, size, 1);

  /* Version info blocks */
  if (version >= 7) {
    reserve_rect(bitmap, size, 0, size - 11, 6, 3);
    reserve_rect(bitmap, size, size - 11, 0, 3, 6);
  }

  /* Alignment patterns: 5x5 around each center, skipping the three
   * combinations that coincide with the finder patterns */
  int a = 0;
  while (a < QUIRC_MAX_ALIGNMENT && ver->apat[a])
    a++;

  for (int p = 0; p < a; p++) {
    for (int r = 0; r < a; r++) {
      if ((p == 0 && r == 0) || (p == 0 && r == a - 1) ||
          (p == a - 1 && r == 0))
        continue;
      reserve_rect(bitmap, size, ver->apat[p] - 2, ver->apat[r] - 2, 5, 5);
    }
  }
}

HOT_FUNC
static k_quirc_error_t read_data(const struct quirc_code *code,
                                 struct quirc_data *data,
                                 struct datastream *ds) {
  const int size = code->size;
  const uint8_t *bitmap = code->cell_bitmap;
  uint8_t reserved[K_QUIRC_MAX_BITMAP];
  uint8_t mtab[12][12];

  /* Verify bitmap fits: (size*size+7)/8 must fit in K_QUIRC_MAX_BITMAP */
  if (size <= 0 || (size_t)((size * size + 7) >> 3) > K_QUIRC_MAX_BITMAP)
    return K_QUIRC_ERROR_INVALID_GRID_SIZE;

  build_reserved_bitmap(data->version, size, reserved);
  build_mask_table(data->mask, mtab);

  int y = size - 1;
  int ymod = y % 12;
  int x = size - 1;
  int dir = -1;
  uint8_t *raw = ds->raw;
  int raw_len = 0;
  uint32_t acc = 0;
  int acc_bits = 0;
  int total_bits = 0;

  while (x > 0) {
    if (x == 6)
      x--;

    const int xm0 = x % 12;
    const int xm1 = (xm0 == 0) ? 11 : xm0 - 1;
    const int bit_step = dir * size;
    int bit0 = y * size + x;

    for (int row = 0; row < size; row++) {
      const uint8_t *mrow = mtab[ymod];

      if (!((reserved[bit0 >> 3] >> (bit0 & 7)) & 1)) {
        uint32_t v = ((bitmap[bit0 >> 3] >> (bit0 & 7)) & 1u) ^ mrow[xm0];
        acc = (acc << 1) | v;
        if (++acc_bits == 8) {
          raw[raw_len++] = (uint8_t)acc;
          acc = 0;
          acc_bits = 0;
        }
        total_bits++;
      }

      int bit1 = bit0 - 1;
      if (!((reserved[bit1 >> 3] >> (bit1 & 7)) & 1)) {
        uint32_t v = ((bitmap[bit1 >> 3] >> (bit1 & 7)) & 1u) ^ mrow[xm1];
        acc = (acc << 1) | v;
        if (++acc_bits == 8) {
          raw[raw_len++] = (uint8_t)acc;
          acc = 0;
          acc_bits = 0;
        }
        total_bits++;
      }

      if (row + 1 < size) {
        bit0 += bit_step;
        y += dir;
        ymod += dir;
        if (ymod == 12)
          ymod = 0;
        else if (ymod < 0)
          ymod = 11;
      }
    }

    dir = -dir;
    x -= 2;
  }

  if (acc_bits)
    raw[raw_len] = (uint8_t)(acc << (8 - acc_bits));
  ds->data_bits = total_bits;

  return K_QUIRC_SUCCESS;
}

static k_quirc_error_t codestream_ecc(struct quirc_data *data,
                                      struct datastream *ds) {
  const struct quirc_version_info *ver = &quirc_version_db[data->version];
  const struct quirc_rs_params *sb_ecc = &ver->ecc[data->ecc_level];
  struct quirc_rs_params lb_ecc;
  const int lb_count =
      (ver->data_bytes - sb_ecc->bs * sb_ecc->ns) / (sb_ecc->bs + 1);
  const int bc = lb_count + sb_ecc->ns;
  const int ecc_offset = sb_ecc->dw * bc + lb_count;
  int dst_offset = 0;

  memcpy(&lb_ecc, sb_ecc, sizeof(lb_ecc));
  lb_ecc.bs++;
  lb_ecc.dw++;

  for (int i = 0; i < bc; i++) {
    uint8_t *dst = ds->data + dst_offset;
    const struct quirc_rs_params *ecc = (i < sb_ecc->ns) ? sb_ecc : &lb_ecc;
    const int num_ec = ecc->bs - ecc->dw;
    k_quirc_error_t err;

    for (int j = 0; j < sb_ecc->dw; j++)
      dst[j] = ds->raw[j * bc + i];
    if (i >= sb_ecc->ns)
      dst[sb_ecc->dw] = ds->raw[sb_ecc->dw * bc + i - sb_ecc->ns];
    for (int j = 0; j < num_ec; j++)
      dst[ecc->dw + j] = ds->raw[ecc_offset + j * bc + i];

    err = correct_block(dst, ecc);
    if (err)
      return err;

    dst_offset += ecc->dw;
  }

  ds->data_bits = dst_offset * 8;

  return K_QUIRC_SUCCESS;
}

static inline int bits_remaining(const struct datastream *ds) {
  return ds->data_bits - ds->ptr;
}

static int take_bits(struct datastream *ds, int len) {
  int ret = 0;

  while (len && (ds->ptr < ds->data_bits)) {
    uint8_t b = ds->data[ds->ptr >> 3];
    int bitpos = ds->ptr & 7;

    ret <<= 1;
    if ((b << bitpos) & 0x80)
      ret |= 1;

    ds->ptr++;
    len--;
  }

  return ret;
}

/*
 * Payload decoding
 */
static K_QUIRC_WARN_UNUSED_RESULT k_quirc_error_t numeric_tuple(
    struct quirc_data *data, struct datastream *ds, int bits, int digits) {
  int tuple;
  int i;

  if (bits_remaining(ds) < bits)
    return K_QUIRC_ERROR_DATA_UNDERFLOW;

  tuple = take_bits(ds, bits);

  for (i = digits - 1; i >= 0; i--) {
    data->payload[data->payload_len + i] = tuple % 10 + '0';
    tuple /= 10;
  }

  /* 10, 7 and 4 bits hold more than 999, 99 and 9.  What is left over is a
   * digit the group has no place for, and dropping it would hand back digits
   * the symbol does not say. */
  if (tuple)
    return K_QUIRC_ERROR_INVALID_SYMBOL;

  data->payload_len += digits;
  return K_QUIRC_SUCCESS;
}

static k_quirc_error_t decode_numeric(struct quirc_data *data,
                                      struct datastream *ds) {
  int bits = 14;
  int count;

  if (data->version < 10)
    bits = 10;
  else if (data->version < 27)
    bits = 12;

  count = take_bits(ds, bits);
  if (data->payload_len + count + 1 > K_QUIRC_MAX_PAYLOAD)
    return K_QUIRC_ERROR_DATA_OVERFLOW;

  while (count >= 3) {
    k_quirc_error_t err = numeric_tuple(data, ds, 10, 3);
    if (err)
      return err;
    count -= 3;
  }

  if (count >= 2)
    return numeric_tuple(data, ds, 7, 2);
  if (count)
    return numeric_tuple(data, ds, 4, 1);

  return K_QUIRC_SUCCESS;
}

/* The alphanumeric character set has exactly 45 entries. Declaring the array
 * with an explicit bound makes a too-long literal a compile error, and gives
 * the range checks in decode_alpha() a single source of truth. */
#define ALPHA_MAP_LEN 45
static const char alpha_map[ALPHA_MAP_LEN + 1] =
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";

static k_quirc_error_t decode_alpha(struct quirc_data *data,
                                    struct datastream *ds) {
  int bits = 13;
  int count;

  if (data->version < 10)
    bits = 9;
  else if (data->version < 27)
    bits = 11;

  count = take_bits(ds, bits);
  if (data->payload_len + count + 1 > K_QUIRC_MAX_PAYLOAD)
    return K_QUIRC_ERROR_DATA_OVERFLOW;

  while (count >= 2) {
    int d;

    if (bits_remaining(ds) < 11)
      return K_QUIRC_ERROR_DATA_UNDERFLOW;

    d = take_bits(ds, 11);
    /* 11 bits hold 0..2047, but only 0..2024 encode a valid character pair.
     * Values above that would index alpha_map[45], its NUL terminator, and
     * splice an embedded NUL into a payload callers treat as a C string. */
    if (d >= ALPHA_MAP_LEN * ALPHA_MAP_LEN)
      return K_QUIRC_ERROR_INVALID_SYMBOL;
    data->payload[data->payload_len++] = alpha_map[d / ALPHA_MAP_LEN];
    data->payload[data->payload_len++] = alpha_map[d % ALPHA_MAP_LEN];
    count -= 2;
  }

  if (count) {
    int d;

    if (bits_remaining(ds) < 6)
      return K_QUIRC_ERROR_DATA_UNDERFLOW;

    d = take_bits(ds, 6);
    /* 6 bits hold 0..63 but the map has only 45 entries: without this check
     * values 45..63 read up to 18 bytes past the array and copy them into
     * the decoded payload. */
    if (d >= ALPHA_MAP_LEN)
      return K_QUIRC_ERROR_INVALID_SYMBOL;
    data->payload[data->payload_len++] = alpha_map[d];
  }

  return K_QUIRC_SUCCESS;
}

static k_quirc_error_t decode_byte(struct quirc_data *data,
                                   struct datastream *ds) {
  int bits = 16;
  int count;

  if (data->version < 10)
    bits = 8;

  count = take_bits(ds, bits);
  if (data->payload_len + count + 1 > K_QUIRC_MAX_PAYLOAD)
    return K_QUIRC_ERROR_DATA_OVERFLOW;

  while (count) {
    if (bits_remaining(ds) < 8)
      return K_QUIRC_ERROR_DATA_UNDERFLOW;

    data->payload[data->payload_len++] = take_bits(ds, 8);
    count--;
  }

  return K_QUIRC_SUCCESS;
}

static k_quirc_error_t decode_kanji(struct quirc_data *data,
                                    struct datastream *ds) {
  int bits = 12;
  int count;

  if (data->version < 10)
    bits = 8;
  else if (data->version < 27)
    bits = 10;

  count = take_bits(ds, bits);
  if (data->payload_len + count * 2 + 1 > K_QUIRC_MAX_PAYLOAD)
    return K_QUIRC_ERROR_DATA_OVERFLOW;

  while (count) {
    int d;
    int ms_byte, ls_byte;

    if (bits_remaining(ds) < 13)
      return K_QUIRC_ERROR_DATA_UNDERFLOW;

    d = take_bits(ds, 13);
    ms_byte = d / 0xc0;
    ls_byte = d % 0xc0;
    d = ms_byte * 256 + ls_byte;

    if (d + 0x8140 <= 0x9ffc)
      d += 0x8140;
    else
      d += 0xc140;

    data->payload[data->payload_len++] = d >> 8;
    data->payload[data->payload_len++] = d & 0xff;
    count--;
  }

  return K_QUIRC_SUCCESS;
}

/* A designator is one, two or three codewords, and the leading bits of the
 * first say which: 0bbbbbbb, 10bbbbbb bbbbbbbb, 110bbbbb bbbbbbbb bbbbbbbb.
 * They are not part of the assignment number.  111xxxxx opens no designator,
 * and the three-codeword form can say more than the 999999 numbers stop at. */
static k_quirc_error_t decode_eci(struct quirc_data *data,
                                  struct datastream *ds) {
  uint32_t eci;

  if (bits_remaining(ds) < 8)
    return K_QUIRC_ERROR_DATA_UNDERFLOW;

  eci = (uint32_t)take_bits(ds, 8);

  if ((eci & 0xc0) == 0x80) {
    if (bits_remaining(ds) < 8)
      return K_QUIRC_ERROR_DATA_UNDERFLOW;

    eci = ((eci & 0x3f) << 8) | (uint32_t)take_bits(ds, 8);
  } else if ((eci & 0xe0) == 0xc0) {
    if (bits_remaining(ds) < 16)
      return K_QUIRC_ERROR_DATA_UNDERFLOW;

    eci = ((eci & 0x1f) << 16) | (uint32_t)take_bits(ds, 16);
    if (eci > 999999)
      return K_QUIRC_ERROR_INVALID_SYMBOL;
  } else if (eci & 0x80) {
    return K_QUIRC_ERROR_INVALID_SYMBOL;
  }

  data->eci = eci;
  return K_QUIRC_SUCCESS;
}

static k_quirc_error_t decode_payload(struct quirc_data *data,
                                      struct datastream *ds) {
  bool eci_seen = false;

  while (bits_remaining(ds) >= 4) {
    k_quirc_error_t err = K_QUIRC_SUCCESS;
    int type = take_bits(ds, 4);

    switch (type) {
    case K_QUIRC_DATA_TYPE_NUMERIC:
      err = decode_numeric(data, ds);
      break;

    case K_QUIRC_DATA_TYPE_ALPHA:
      err = decode_alpha(data, ds);
      break;

    case K_QUIRC_DATA_TYPE_BYTE:
      err = decode_byte(data, ds);
      break;

    case K_QUIRC_DATA_TYPE_KANJI:
      err = decode_kanji(data, ds);
      break;

    case 7:
      /* A designator can only appear once, and only at the start of all
       * data. */
      if (eci_seen || data->data_type)
        return K_QUIRC_ERROR_UNKNOWN_DATA_TYPE;
      eci_seen = true;
      err = decode_eci(data, ds);
      break;

    case 0:
      /* The terminator.  A symbol filled to within four bits of its capacity
       * has none, or part of one, and ends by leaving the loop instead. */
      goto done;

    default:
      /* Structured Append, FNC1 and the reserved indicators.  Upstream quirc
       * ends the data here as it does at a terminator, which hands back as a
       * whole message one part of several, or whatever came before a segment
       * this decoder cannot read - nothing at all, when it is the first. */
      return K_QUIRC_ERROR_UNKNOWN_DATA_TYPE;
    }

    if (err)
      return err;

    /* Accumulate rather than assign. The mode constants are distinct bits, and
     * a symbol may carry several segments; overwriting left only the last
     * non-ECI mode visible, so a Kanji segment followed by any other segment
     * reported the trailing mode and slipped past callers that reject Kanji. */
    if (type != 7)
      data->data_type |= type;
  }
done:

  data->payload[data->payload_len] = 0;
  return K_QUIRC_SUCCESS;
}

/*
 * Public decode functions
 */
k_quirc_error_t quirc_decode_internal(const struct quirc_code *code,
                                      struct quirc_data *data,
                                      struct datastream *ds) {
  k_quirc_error_t err;

  if (!code || !data || !ds)
    return K_QUIRC_ERROR_ALLOC_FAILED;

  if (code->size <= 0 || (code->size - 17) % 4)
    return K_QUIRC_ERROR_INVALID_GRID_SIZE;

  data->version = (code->size - 17) / 4;

  if (data->version < 1 || data->version > QUIRC_MAX_VERSION) {
    return K_QUIRC_ERROR_INVALID_VERSION;
  }

  ds->data_bits = 0;
  ds->ptr = 0;
  data->ecc_level = 0;
  data->mask = 0;
  data->data_type = 0;
  data->payload_len = 0;
  data->eci = 0;
  data->payload[0] = 0;

  err = read_format(code, data, 0);
  if (err) {
    err = read_format(code, data, 1);
    if (err)
      return err;
  }

  err = read_data(code, data, ds);
  if (err)
    return err;

  err = codestream_ecc(data, ds);
  if (err)
    return err;

  err = decode_payload(data, ds);
  return err;
}

void quirc_extract_internal(const struct k_quirc *q, int index,
                            struct quirc_code *code) {
  quirc_extract_nudged(q, index, code, 0.0f, 0.0f);
}

/* Extract the grid with the far (extrapolated) corner nudged by (du,dv)
 * modules.  The nudge is applied in grid space with a bilinear weight that
 * is zero at the three capstone-anchored corners and 1 at the corner
 * opposite the corner capstone, so retries bend only the part of the fit
 * that has no capstone anchoring it (v1 codes have no alignment pattern -
 * that corner is pure extrapolation).  Called with (0,0) for the normal
 * extraction. */
HOT_FUNC
void quirc_extract_nudged(const struct k_quirc *q, int index,
                          struct quirc_code *code, float du, float dv) {
  const struct quirc_grid *qr = &q->grids[index];
  const int max_grid_size = QUIRC_MAX_VERSION * 4 + 17;

  if (index < 0 || index >= q->num_grids)
    return;

  /* Bounds check to prevent buffer overflow in cell_bitmap */
  if (qr->grid_size < 21 || qr->grid_size > max_grid_size) {
    K_QUIRC_LOGW(TAG, "Grid size %d outside supported range 21..%d",
                 qr->grid_size, max_grid_size);
    memset(code, 0, sizeof(*code));
    return;
  }

  const int gs = qr->grid_size;
  const float fgs = (float)gs;
  const float *c = qr->c;

  perspective_map(c, 0.0f, 0.0f, &code->corners[0]);
  perspective_map(c, fgs, 0.0f, &code->corners[1]);
  perspective_map(c, fgs, fgs, &code->corners[2]);
  perspective_map(c, 0.0f, fgs, &code->corners[3]);

  code->size = gs;

  const int w = q->w;
  const int h = q->h;
  const float fw = (float)w;
  const float fh = (float)h;
  const quirc_pixel_t *pixels = q->pixels;
  uint8_t *bitmap = code->cell_bitmap;
  const bool nudged = (du != 0.0f) || (dv != 0.0f);
  const float inv_gs2 = 1.0f / (fgs * fgs);

  /* Fast path when un-nudged, all four corners lie strictly inside the frame
   * with margin, and the linear denominator stays positive and slow-varying:
   * convexity of a projective map guarantees every cell lands in bounds, so
   * per-cell FP bounds checks can be omitted safely. */
  bool all_in_bounds = false;
  if (!nudged) {
    float d00 = 1.0f;
    float d10 = c[6] * fgs + 1.0f;
    float d01 = c[7] * fgs + 1.0f;
    float d11 = c[6] * fgs + c[7] * fgs + 1.0f;
    float dmin = d00 < d10 ? d00 : d10;
    if (d01 < dmin)
      dmin = d01;
    if (d11 < dmin)
      dmin = d11;
    if (dmin > 1e-4f && fabsf(c[6]) <= 0.02f * dmin) {
      all_in_bounds = true;
      for (int k = 0; k < 4; k++) {
        if (code->corners[k].x < 2 || code->corners[k].x > w - 3 ||
            code->corners[k].y < 2 || code->corners[k].y > h - 3) {
          all_in_bounds = false;
          break;
        }
      }
    }
  }

  int byte_idx = 0;
  uint32_t byte_acc = 0;
  int bit_pos = 0;

  if (LIKELY(all_in_bounds)) {
    const float c0 = c[0], c1 = c[1], c2 = c[2];
    const float c3 = c[3], c4 = c[4], c5 = c[5];
    const float c6 = c[6], c7 = c[7];
    const float mx_step = c0 + 0.5f * c6;
    const float my_step = c3 + 0.5f * c6;

    for (int y = 0; y < gs; y++) {
      float vy = (float)y + 0.5f;
      float den = c6 * 0.5f + c7 * vy + 1.0f;
      float mx = c0 * 0.5f + c1 * vy + c2 + 0.5f * den;
      float my = c3 * 0.5f + c4 * vy + c5 + 0.5f * den;
      float inv = 1.0f / den;

      for (int x = 0; x < gs; x++) {
        inv *= 2.0f - den * inv;
        int px = (int)(mx * inv);
        int py = (int)(my * inv);
        mx += mx_step;
        my += my_step;
        den += c6;

        byte_acc |= (uint32_t)(pixels[py * w + px] != 0) << bit_pos;
        if (++bit_pos == 8) {
          bitmap[byte_idx++] = (uint8_t)byte_acc;
          byte_acc = 0;
          bit_pos = 0;
        }
      }
    }
  } else {
    /* Along a fixed row y, even the bilinear nudge un = (1 + du*s)*ux and
     * vn = vy + (dv*s)*ux is linear in x, so forward differencing + Newton
     * reciprocal works identically for both normal and nudged extraction. */
    for (int y = 0; y < gs; y++) {
      float vy = (float)y + 0.5f;
      float s = vy * inv_gs2;
      float du_x = 1.0f + du * s;
      float dv_x = dv * s;
      float un0 = 0.5f * du_x;
      float vn0 = vy + 0.5f * dv_x;

      float den = c[6] * un0 + c[7] * vn0 + 1.0f;
      float den_step = c[6] * du_x + c[7] * dv_x;
      float mx = c[0] * un0 + c[1] * vn0 + c[2] + 0.5f * den;
      float my = c[3] * un0 + c[4] * vn0 + c[5] + 0.5f * den;
      float mx_step = c[0] * du_x + c[1] * dv_x + 0.5f * den_step;
      float my_step = c[3] * du_x + c[4] * dv_x + 0.5f * den_step;
      float inv = 1.0f / den;

      for (int x = 0; x < gs; x++) {
        inv *= 2.0f - den * inv;
        float fx = mx * inv;
        float fy = my * inv;
        mx += mx_step;
        my += my_step;
        den += den_step;

        /* Bounds are tested before the conversion, not after it.  Where the
         * fit's denominator crosses zero inside the grid the reciprocal runs
         * away, and converting an infinity, a NaN or anything else an int
         * cannot hold is undefined; all of those fail here, as a cell off the
         * image does.  Truncation takes (-1, 0) to pixel 0, hence the -1. */
        if (fx > -1.0f && fx < fw && fy > -1.0f && fy < fh) {
          int px = (int)fx;
          int py = (int)fy;
          byte_acc |= (uint32_t)(pixels[py * w + px] != 0) << bit_pos;
        }
        if (++bit_pos == 8) {
          bitmap[byte_idx++] = (uint8_t)byte_acc;
          byte_acc = 0;
          bit_pos = 0;
        }
      }
    }
  }

  if (bit_pos)
    bitmap[byte_idx] = (uint8_t)byte_acc;
}
