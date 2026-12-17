/*
 * Payload-decoder segment tests.
 *
 * The validation suite only ever feeds well-formed symbols that this project
 * generated itself, so it cannot reach the defects covered here: they need a
 * symbol that passes Reed-Solomon and *then* carries a bit pattern the
 * project's encoder never emits.
 *
 *   - decode_alpha() indexed a 45-entry table with raw 6-bit (0..63) and
 *     11-bit (0..2047) fields.  Values 45..63 read past the array into
 *     adjacent .rodata and copied it into the payload; 2025..2047 landed on
 *     the NUL terminator and spliced an embedded NUL into a buffer callers
 *     treat as a C string.
 *
 *   - decode_payload() assigned data_type per segment instead of accumulating
 *     it.  A QR code may mix modes, so [Kanji][byte] reported BYTE and slipped
 *     past callers that reject Kanji by testing that field.
 *
 *   - decode_payload() took every indicator it does not read for a
 *     terminator, and decode_numeric() dropped what a group held beyond its
 *     digits.  Both returned success with data the symbol does not say.
 *
 * Driving decode_payload() directly - rather than building images - keeps the
 * cases exact and deterministic: the bitstream under test is the one written
 * here, with no encoder, ECC or optics in between.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Pulled in as source so the static segment decoders are reachable.  The
 * build must therefore not also link k_quirc_decode.c into this target. */
#include "k_quirc_decode.c"

/* Version 1 keeps every count field at its narrow width: 9 bits for
 * alphanumeric, 8 for byte and Kanji.  See decode_alpha/byte/kanji. */
#define TEST_VERSION 1

#define MODE_NUMERIC K_QUIRC_DATA_TYPE_NUMERIC
#define MODE_ALPHA K_QUIRC_DATA_TYPE_ALPHA
#define MODE_BYTE K_QUIRC_DATA_TYPE_BYTE
#define MODE_KANJI K_QUIRC_DATA_TYPE_KANJI
#define MODE_ECI 7

static int failures;

static void fail(const char *what, const char *fmt, ...) {
  va_list ap;

  fprintf(stderr, "%s: ", what);
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fprintf(stderr, "\n");
  failures++;
}

/*
 * Bit writer - MSB first, matching take_bits().
 */
typedef struct {
  uint8_t bytes[K_QUIRC_MAX_PAYLOAD];
  int len;
} bitbuf_t;

static void put_bits(bitbuf_t *b, unsigned value, int count) {
  for (int i = count - 1; i >= 0; i--) {
    if (value & (1u << i))
      b->bytes[b->len >> 3] |= (uint8_t)(0x80 >> (b->len & 7));
    b->len++;
  }
}

/* Run a hand-built bitstream through the payload decoder. */
static k_quirc_error_t decode_as(const bitbuf_t *b, struct quirc_data *data,
                                 int version) {
  static struct datastream ds;

  memset(&ds, 0, sizeof(ds));
  memcpy(ds.data, b->bytes, (size_t)((b->len + 7) / 8));
  ds.data_bits = b->len;

  memset(data, 0, sizeof(*data));
  data->version = version;

  return decode_payload(data, &ds);
}

static k_quirc_error_t decode(const bitbuf_t *b, struct quirc_data *data) {
  return decode_as(b, data, TEST_VERSION);
}

/*
 * PR303-001 - alphanumeric range checks.
 *
 * Odd character counts end in a 6-bit field; even ones pack two characters
 * into 11 bits.  Both are checked at the boundary and beyond it.
 */
typedef void (*alpha_builder_t)(bitbuf_t *, unsigned);

static void alpha_tail(bitbuf_t *b, unsigned d) {
  put_bits(b, MODE_ALPHA, 4);
  put_bits(b, 1, 9); /* one character */
  put_bits(b, d, 6);
}

static void alpha_pair(bitbuf_t *b, unsigned d) {
  put_bits(b, MODE_ALPHA, 4);
  put_bits(b, 2, 9); /* two characters */
  put_bits(b, d, 11);
}

static void check_alpha_accepted(const char *what, alpha_builder_t build,
                                 unsigned d, const char *expect) {
  bitbuf_t b = {{0}, 0};
  struct quirc_data data;
  const int want_len = (int)strlen(expect);

  build(&b, d);
  const k_quirc_error_t err = decode(&b, &data);

  if (err != K_QUIRC_SUCCESS) {
    fail(what, "err %d (%s), expected success", err, k_quirc_strerror(err));
    return;
  }
  if (data.payload_len != want_len) {
    fail(what, "payload_len %d, expected %d", data.payload_len, want_len);
    return;
  }
  if (memcmp(data.payload, expect, (size_t)want_len))
    fail(what, "payload \"%s\", expected \"%s\"", (const char *)data.payload,
         expect);
}

static void check_alpha_rejected(const char *what, alpha_builder_t build,
                                 unsigned d) {
  bitbuf_t b = {{0}, 0};
  struct quirc_data data;

  build(&b, d);
  const k_quirc_error_t err = decode(&b, &data);

  if (err != K_QUIRC_ERROR_INVALID_SYMBOL)
    fail(what, "err %d (%s), expected INVALID_SYMBOL", err,
         k_quirc_strerror(err));
}

static void test_alpha_bounds(void) {
  /* alpha_map[44] is ':', the last entry; [45] is the NUL terminator. */
  check_alpha_accepted("alpha 6-bit d=44", alpha_tail, 44, ":");
  check_alpha_rejected("alpha 6-bit d=45", alpha_tail, 45);
  check_alpha_rejected("alpha 6-bit d=63", alpha_tail, 63);

  /* 44*45 + 44 == 2024 is the largest encodable pair. */
  check_alpha_accepted("alpha 11-bit d=0", alpha_pair, 0, "00");
  check_alpha_accepted("alpha 11-bit d=2024", alpha_pair, 2024, "::");
  check_alpha_rejected("alpha 11-bit d=2025", alpha_pair, 2025);
  check_alpha_rejected("alpha 11-bit d=2047", alpha_pair, 2047);
}

/*
 * PR303-007 - data_type must be the OR of every segment mode present.
 */
static void put_kanji(bitbuf_t *b) {
  put_bits(b, MODE_KANJI, 4);
  put_bits(b, 1, 8);  /* one character */
  put_bits(b, 0, 13); /* decodes to Shift-JIS 0x8140 */
}

static void put_byte(bitbuf_t *b) {
  put_bits(b, MODE_BYTE, 4);
  put_bits(b, 1, 8); /* one byte */
  put_bits(b, 'A', 8);
}

static void put_numeric(bitbuf_t *b) {
  put_bits(b, MODE_NUMERIC, 4);
  put_bits(b, 1, 10); /* one digit */
  put_bits(b, 7, 4);
}

static void put_alpha(bitbuf_t *b) {
  put_bits(b, MODE_ALPHA, 4);
  put_bits(b, 1, 9);
  put_bits(b, 10, 6); /* 'A' */
}

static void check_data_type(const char *what, const bitbuf_t *b, int expect) {
  struct quirc_data data;
  const k_quirc_error_t err = decode(b, &data);

  if (err != K_QUIRC_SUCCESS) {
    fail(what, "err %d (%s), expected success", err, k_quirc_strerror(err));
    return;
  }
  if (data.data_type != expect)
    fail(what, "data_type %d, expected %d", data.data_type, expect);
}

static void test_data_type_accumulates(void) {
  bitbuf_t b;

  /* Single-mode symbols keep reporting exactly their own mode. */
  b = (bitbuf_t){{0}, 0};
  put_numeric(&b);
  check_data_type("numeric only", &b, MODE_NUMERIC);

  b = (bitbuf_t){{0}, 0};
  put_alpha(&b);
  check_data_type("alpha only", &b, MODE_ALPHA);

  b = (bitbuf_t){{0}, 0};
  put_byte(&b);
  check_data_type("byte only", &b, MODE_BYTE);

  b = (bitbuf_t){{0}, 0};
  put_kanji(&b);
  check_data_type("kanji only", &b, MODE_KANJI);

  /* The regressions: a trailing segment must not hide a leading one, and a
   * leading segment must not hide a trailing one. */
  b = (bitbuf_t){{0}, 0};
  put_kanji(&b);
  put_byte(&b);
  check_data_type("kanji then byte", &b, MODE_KANJI | MODE_BYTE);

  b = (bitbuf_t){{0}, 0};
  put_byte(&b);
  put_kanji(&b);
  check_data_type("byte then kanji", &b, MODE_BYTE | MODE_KANJI);

  b = (bitbuf_t){{0}, 0};
  put_numeric(&b);
  put_alpha(&b);
  check_data_type("numeric then alpha", &b, MODE_NUMERIC | MODE_ALPHA);

  b = (bitbuf_t){{0}, 0};
  put_kanji(&b);
  put_byte(&b);
  put_numeric(&b);
  check_data_type("kanji, byte, numeric", &b,
                  MODE_KANJI | MODE_BYTE | MODE_NUMERIC);
}

/* ECI is mode 7, an encoding declaration rather than a segment mode, and must
 * stay out of the mask - otherwise it would read as NUMERIC|ALPHA|BYTE. */
static void test_eci_excluded(void) {
  bitbuf_t b = {{0}, 0};
  struct quirc_data data;

  put_bits(&b, MODE_ECI, 4);
  put_bits(&b, 26, 8); /* ECI 26 - UTF-8 */
  put_byte(&b);

  const k_quirc_error_t err = decode(&b, &data);
  if (err != K_QUIRC_SUCCESS) {
    fail("eci then byte", "err %d (%s), expected success", err,
         k_quirc_strerror(err));
    return;
  }
  if (data.data_type != MODE_BYTE)
    fail("eci then byte", "data_type %d, expected %d", data.data_type,
         MODE_BYTE);
  if (data.eci != 26)
    fail("eci then byte", "eci %u, expected 26", data.eci);
}

/*
 * An ECI designator is one, two or three codewords, and the leading bits of
 * the first say which: 0bbbbbbb, 10bbbbbb bbbbbbbb, 110bbbbb bbbbbbbb bbbbbbbb.
 * Those bits used to be left in the number, so ECI 26 written in two codewords
 * read as 32794.  A first codeword of 111xxxxx opens no designator and was
 * taken for a one-codeword value, and the three-codeword form went unchecked
 * against the 999999 that assignment numbers stop at.
 */
static void check_eci(const char *what, const uint8_t *designator, int count,
                      k_quirc_error_t want_err, uint32_t want_eci) {
  bitbuf_t b = {{0}, 0};
  struct quirc_data data;

  put_bits(&b, MODE_ECI, 4);
  for (int i = 0; i < count; i++)
    put_bits(&b, designator[i], 8);
  if (want_err == K_QUIRC_SUCCESS)
    put_byte(&b); /* read only if the designator ended where it should */

  const k_quirc_error_t err = decode(&b, &data);
  if (err != want_err) {
    fail(what, "err %d (%s), expected %d (%s)", err, k_quirc_strerror(err),
         want_err, k_quirc_strerror(want_err));
    return;
  }
  if (err != K_QUIRC_SUCCESS)
    return;
  if (data.eci != want_eci)
    fail(what, "eci %u, expected %u", data.eci, want_eci);
  if (data.payload_len != 1 || data.payload[0] != 'A')
    fail(what, "payload_len %d, expected the byte after the designator",
         data.payload_len);
}

static void test_eci_designators(void) {
  static const struct {
    const char *what;
    uint8_t designator[3];
    int count;
    k_quirc_error_t err;
    uint32_t eci;
  } cases[] = {
      {"eci 0", {0x00}, 1, K_QUIRC_SUCCESS, 0},
      {"eci 26", {0x1a}, 1, K_QUIRC_SUCCESS, 26},
      {"eci 127", {0x7f}, 1, K_QUIRC_SUCCESS, 127},
      {"eci 26 in two codewords", {0x80, 0x1a}, 2, K_QUIRC_SUCCESS, 26},
      {"eci 128", {0x80, 0x80}, 2, K_QUIRC_SUCCESS, 128},
      {"eci 899", {0x83, 0x83}, 2, K_QUIRC_SUCCESS, 899},
      {"eci 16383", {0xbf, 0xff}, 2, K_QUIRC_SUCCESS, 16383},
      {"eci 128 in three codewords",
       {0xc0, 0x00, 0x80},
       3,
       K_QUIRC_SUCCESS,
       128},
      {"eci 16384", {0xc0, 0x40, 0x00}, 3, K_QUIRC_SUCCESS, 16384},
      {"eci 999999", {0xcf, 0x42, 0x3f}, 3, K_QUIRC_SUCCESS, 999999},
      {"eci 1000000", {0xcf, 0x42, 0x40}, 3, K_QUIRC_ERROR_INVALID_SYMBOL, 0},
      {"eci 2097151", {0xdf, 0xff, 0xff}, 3, K_QUIRC_ERROR_INVALID_SYMBOL, 0},
      {"two codewords, one present",
       {0x80},
       1,
       K_QUIRC_ERROR_DATA_UNDERFLOW,
       0},
      {"three codewords, two present",
       {0xc0, 0x00},
       2,
       K_QUIRC_ERROR_DATA_UNDERFLOW,
       0},
  };
  char what[64];

  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    check_eci(cases[i].what, cases[i].designator, cases[i].count, cases[i].err,
              cases[i].eci);

  for (unsigned first = 0xe0; first <= 0xff; first++) {
    const uint8_t designator = (uint8_t)first;

    snprintf(what, sizeof(what), "eci first codeword 0x%02x", first);
    check_eci(what, &designator, 1, K_QUIRC_ERROR_INVALID_SYMBOL, 0);
  }
}

/*
 * How a payload ends.
 *
 * Data that fills its symbol has no terminator, or the first bits of one, and
 * must still be read; otherwise 0000 ends it, with padding behind.  Every
 * other indicator that is not a segment this decoder reads - Structured
 * Append, FNC1, the reserved ones - used to end the data as a terminator
 * does, so one part of a split message came back as a whole one, and a symbol
 * opening with such a segment as an empty success.
 */
static void check_one_byte(const char *what, const bitbuf_t *b) {
  struct quirc_data data;
  const k_quirc_error_t err = decode(b, &data);

  if (err != K_QUIRC_SUCCESS)
    fail(what, "err %d (%s), expected success", err, k_quirc_strerror(err));
  else if (data.payload_len != 1 || data.payload[0] != 'A')
    fail(what, "payload_len %d, expected 1", data.payload_len);
}

static void check_unknown_mode(const char *what, const bitbuf_t *b) {
  struct quirc_data data;
  const k_quirc_error_t err = decode(b, &data);

  if (err != K_QUIRC_ERROR_UNKNOWN_DATA_TYPE)
    fail(what, "err %d (%s), expected UNKNOWN_DATA_TYPE", err,
         k_quirc_strerror(err));
}

static void test_end_of_data(void) {
  bitbuf_t b;
  char what[64];

  b = (bitbuf_t){{0}, 0};
  put_byte(&b);
  check_one_byte("byte without terminator", &b);

  for (int bits = 1; bits < 4; bits++) {
    b = (bitbuf_t){{0}, 0};
    put_byte(&b);
    put_bits(&b, 0, bits);
    snprintf(what, sizeof(what), "byte, %d bits of terminator", bits);
    check_one_byte(what, &b);
  }

  b = (bitbuf_t){{0}, 0};
  put_byte(&b);
  put_bits(&b, 0, 4); /* terminator */
  put_bits(&b, 0, 4); /* to the byte boundary */
  put_bits(&b, 0xec, 8);
  put_bits(&b, 0x11, 8);
  check_one_byte("byte, terminator, padding", &b);

  for (unsigned mode = 1; mode < 16; mode++) {
    if (mode == MODE_NUMERIC || mode == MODE_ALPHA || mode == MODE_BYTE ||
        mode == MODE_KANJI || mode == MODE_ECI)
      continue;

    b = (bitbuf_t){{0}, 0};
    put_bits(&b, mode, 4);
    put_bits(&b, 0, 20);
    snprintf(what, sizeof(what), "mode %u first", mode);
    check_unknown_mode(what, &b);

    b = (bitbuf_t){{0}, 0};
    put_byte(&b);
    put_bits(&b, mode, 4);
    put_bits(&b, 0, 20);
    snprintf(what, sizeof(what), "byte then mode %u", mode);
    check_unknown_mode(what, &b);
  }
}

/*
 * One designator, ahead of all data.
 *
 * k_quirc_data_t.eci is a single value, and a symbol may carry several
 * designators, each for the segments after it.  Every one used to overwrite
 * the last, so [ECI 3][bytes][ECI 26] came back as eci 26 over bytes the
 * symbol declared in another character set.  A designator is read only where
 * it holds for the whole payload, and a symbol with one anywhere else is not
 * read at all.
 */
static void put_eci(bitbuf_t *b, unsigned eci) {
  put_bits(b, MODE_ECI, 4);
  put_bits(b, eci, 8); /* one codeword: 0..127 */
}

static void test_eci_single_leading(void) {
  bitbuf_t b;
  struct quirc_data data;

  b = (bitbuf_t){{0}, 0};
  put_eci(&b, 26);
  put_byte(&b);
  put_eci(&b, 26);
  put_byte(&b);
  check_unknown_mode("eci, byte, eci, byte", &b);

  /* The last designator, over bytes declared under the first. */
  b = (bitbuf_t){{0}, 0};
  put_eci(&b, 3);
  put_byte(&b);
  put_eci(&b, 26);
  put_bits(&b, MODE_BYTE, 4);
  put_bits(&b, 0, 8); /* no bytes */
  check_unknown_mode("eci 3, byte, eci 26, empty byte", &b);

  b = (bitbuf_t){{0}, 0};
  put_eci(&b, 3);
  put_eci(&b, 26);
  put_byte(&b);
  check_unknown_mode("eci, eci, byte", &b);

  b = (bitbuf_t){{0}, 0};
  put_byte(&b);
  put_eci(&b, 26);
  put_byte(&b);
  check_unknown_mode("byte, eci, byte", &b);

  b = (bitbuf_t){{0}, 0};
  put_numeric(&b);
  put_eci(&b, 26);
  put_byte(&b);
  check_unknown_mode("numeric, eci, byte", &b);

  /* 0 is an assignment number too: a first designator of 0 is still one. */
  b = (bitbuf_t){{0}, 0};
  put_eci(&b, 0);
  put_eci(&b, 26);
  put_byte(&b);
  check_unknown_mode("eci 0, eci 26, byte", &b);

  /* A leading designator holds for every segment after it. */
  b = (bitbuf_t){{0}, 0};
  put_eci(&b, 26);
  put_byte(&b);
  put_numeric(&b);
  const k_quirc_error_t err = decode(&b, &data);
  if (err != K_QUIRC_SUCCESS) {
    fail("eci, byte, numeric", "err %d (%s), expected success", err,
         k_quirc_strerror(err));
    return;
  }
  if (data.eci != 26)
    fail("eci, byte, numeric", "eci %u, expected 26", data.eci);
  if (data.data_type != (MODE_BYTE | MODE_NUMERIC))
    fail("eci, byte, numeric", "data_type %d, expected %d", data.data_type,
         MODE_BYTE | MODE_NUMERIC);
  if (data.payload_len != 2 || memcmp(data.payload, "A7", 2))
    fail("eci, byte, numeric", "payload \"%s\", expected \"A7\"",
         (const char *)data.payload);
}

/*
 * Numeric groups hold more than their digits can say: ten bits reach 1023 for
 * three digits, seven reach 127 for two, four reach 15 for one.  The excess
 * used to be dropped, 1000 reading as "000".
 */
static void check_numeric_group(int digits, int bits, unsigned value,
                                const char *expect) {
  bitbuf_t b = {{0}, 0};
  struct quirc_data data;
  char what[64];

  snprintf(what, sizeof(what), "numeric %d-bit group %u", bits, value);
  put_bits(&b, MODE_NUMERIC, 4);
  put_bits(&b, (unsigned)digits, 10);
  put_bits(&b, value, bits);

  const k_quirc_error_t err = decode(&b, &data);
  if (!expect) {
    if (err != K_QUIRC_ERROR_INVALID_SYMBOL)
      fail(what, "err %d (%s), expected INVALID_SYMBOL", err,
           k_quirc_strerror(err));
  } else if (err != K_QUIRC_SUCCESS) {
    fail(what, "err %d (%s), expected success", err, k_quirc_strerror(err));
  } else if (data.payload_len != digits ||
             memcmp(data.payload, expect, (size_t)digits)) {
    fail(what, "payload \"%s\", expected \"%s\"", (const char *)data.payload,
         expect);
  }
}

static void test_numeric_groups(void) {
  check_numeric_group(3, 10, 0, "000");
  check_numeric_group(3, 10, 999, "999");
  check_numeric_group(3, 10, 1000, NULL);
  check_numeric_group(3, 10, 1023, NULL);
  check_numeric_group(2, 7, 99, "99");
  check_numeric_group(2, 7, 100, NULL);
  check_numeric_group(2, 7, 127, NULL);
  check_numeric_group(1, 4, 9, "9");
  check_numeric_group(1, 4, 10, NULL);
  check_numeric_group(1, 4, 15, NULL);
}

/*
 * The longest payload a supported symbol carries is numeric: three digits to
 * ten bits make 3,517 of them at version 27-L, against 1,465 bytes.  The
 * payload buffer was sized by the bytes, so any numeric symbol past 2,559
 * digits - valid, and well within the versions supported - was refused as an
 * overflow.
 */
#define LONGEST_VERSION 27
#define LONGEST_DATA_BITS (1468 * 8) /* version 27-L data codewords */
#define LONGEST_NUMERIC 3517

static void put_numeric_run(bitbuf_t *b, int digits) {
  put_bits(b, MODE_NUMERIC, 4);
  put_bits(b, (unsigned)digits, 14); /* count field from version 27 up */
  for (int i = 0; i + 3 <= digits; i += 3)
    put_bits(b, (unsigned)((i % 10) * 100 + ((i + 1) % 10) * 10 + (i + 2) % 10),
             10);
  if (digits % 3 == 2)
    put_bits(b, (unsigned)(((digits - 2) % 10) * 10 + (digits - 1) % 10), 7);
  else if (digits % 3 == 1)
    put_bits(b, (unsigned)((digits - 1) % 10), 4);
}

static void test_longest_numeric(void) {
  static bitbuf_t b;
  static struct quirc_data data;

  memset(&b, 0, sizeof(b));
  put_numeric_run(&b, LONGEST_NUMERIC);
  if (b.len > LONGEST_DATA_BITS) {
    fail("longest numeric", "test stream of %d bits exceeds the symbol", b.len);
    return;
  }

  k_quirc_error_t err = decode_as(&b, &data, LONGEST_VERSION);
  if (err != K_QUIRC_SUCCESS) {
    fail("longest numeric", "err %d (%s), expected success", err,
         k_quirc_strerror(err));
  } else if (data.payload_len != LONGEST_NUMERIC) {
    fail("longest numeric", "payload_len %d, expected %d", data.payload_len,
         LONGEST_NUMERIC);
  } else {
    for (int i = 0; i < LONGEST_NUMERIC; i++) {
      if (data.payload[i] != '0' + i % 10) {
        fail("longest numeric", "digit %d is 0x%02x", i, data.payload[i]);
        break;
      }
    }
    if (data.payload[LONGEST_NUMERIC] != 0)
      fail("longest numeric", "payload is not NUL-terminated");
  }

  /* A count field can still claim more than the buffer holds, and that is
   * still refused before a digit is written */
  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_NUMERIC, 4);
  put_bits(&b, K_QUIRC_MAX_PAYLOAD, 14);
  err = decode_as(&b, &data, LONGEST_VERSION);
  if (err != K_QUIRC_ERROR_DATA_OVERFLOW)
    fail("numeric count past the buffer", "err %d (%s), expected overflow", err,
         k_quirc_strerror(err));
}

/*
 * Kanji decoding covers both Shift-JIS bands (0x8140..0x9FFC and
 * 0xE040..0xEBBF), plus truncated/overflowing segment handling across all
 * four data modes.
 */
static void test_kanji_and_truncation(void) {
  static bitbuf_t b;
  static struct quirc_data data;

  /* Kanji endpoints:
   *   d = 0x0000 -> 0x8140 (start of lower band)
   *   d = 0x1E * 0xC0 + 0xBC = 0x173C -> 0x9FFC (end of lower band)
   *   d = 0x1F * 0xC0 + 0x00 = 0x1740 -> 0xE040 (start of upper band)
   *   d = 0x2A * 0xC0 + 0x7F = 0x1FFF -> 0xEBBF (end of upper band) */
  static const struct {
    unsigned d;
    uint8_t hi;
    uint8_t lo;
  } kanji_cases[] = {
      {0x0000, 0x81, 0x40},
      {0x173c, 0x9f, 0xfc},
      {0x1740, 0xe0, 0x40},
      {0x1fff, 0xeb, 0xbf},
  };
  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_KANJI, 4);
  put_bits(&b, 4, 8);
  for (size_t i = 0; i < sizeof(kanji_cases) / sizeof(kanji_cases[0]); i++)
    put_bits(&b, kanji_cases[i].d, 13);

  k_quirc_error_t err = decode(&b, &data);
  if (err != K_QUIRC_SUCCESS || data.payload_len != 8 ||
      data.data_type != MODE_KANJI) {
    fail("kanji bands", "err %d (%s), len=%d, type=%d", err,
         k_quirc_strerror(err), data.payload_len, data.data_type);
  } else {
    for (size_t i = 0; i < sizeof(kanji_cases) / sizeof(kanji_cases[0]); i++) {
      if (data.payload[i * 2] != kanji_cases[i].hi ||
          data.payload[i * 2 + 1] != kanji_cases[i].lo)
        fail("kanji bands", "char %zu: got %02x%02x, want %02x%02x", i,
             data.payload[i * 2], data.payload[i * 2 + 1], kanji_cases[i].hi,
             kanji_cases[i].lo);
    }
  }

  /* Truncated bitstreams (underflow) for every segment mode. */
  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_NUMERIC, 4);
  put_bits(&b, 3, 10);
  put_bits(&b, 0, 9); /* needs 10 bits */
  if (decode(&b, &data) != K_QUIRC_ERROR_DATA_UNDERFLOW)
    fail("numeric underflow", "expected DATA_UNDERFLOW");

  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_ALPHA, 4);
  put_bits(&b, 2, 9);
  put_bits(&b, 0, 10); /* needs 11 bits */
  if (decode(&b, &data) != K_QUIRC_ERROR_DATA_UNDERFLOW)
    fail("alpha pair underflow", "expected DATA_UNDERFLOW");

  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_ALPHA, 4);
  put_bits(&b, 1, 9);
  put_bits(&b, 0, 5); /* needs 6 bits */
  if (decode(&b, &data) != K_QUIRC_ERROR_DATA_UNDERFLOW)
    fail("alpha tail underflow", "expected DATA_UNDERFLOW");

  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_BYTE, 4);
  put_bits(&b, 2, 8);
  put_bits(&b, 'A', 8); /* missing second byte */
  if (decode(&b, &data) != K_QUIRC_ERROR_DATA_UNDERFLOW)
    fail("byte underflow", "expected DATA_UNDERFLOW");

  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_KANJI, 4);
  put_bits(&b, 1, 8);
  put_bits(&b, 0, 12); /* needs 13 bits */
  if (decode(&b, &data) != K_QUIRC_ERROR_DATA_UNDERFLOW)
    fail("kanji underflow", "expected DATA_UNDERFLOW");

  /* Buffer overflow checks across alpha, byte, and kanji modes (v27 wide
   * count fields). */
  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_ALPHA, 4);
  put_bits(&b, K_QUIRC_MAX_PAYLOAD, 13);
  if (decode_as(&b, &data, LONGEST_VERSION) != K_QUIRC_ERROR_DATA_OVERFLOW)
    fail("alpha overflow", "expected DATA_OVERFLOW");

  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_BYTE, 4);
  put_bits(&b, K_QUIRC_MAX_PAYLOAD, 16);
  if (decode_as(&b, &data, LONGEST_VERSION) != K_QUIRC_ERROR_DATA_OVERFLOW)
    fail("byte overflow", "expected DATA_OVERFLOW");

  memset(&b, 0, sizeof(b));
  put_bits(&b, MODE_KANJI, 4);
  put_bits(&b, K_QUIRC_MAX_PAYLOAD / 2, 12);
  if (decode_as(&b, &data, LONGEST_VERSION) != K_QUIRC_ERROR_DATA_OVERFLOW)
    fail("kanji overflow", "expected DATA_OVERFLOW");
}

int main(void) {
  test_alpha_bounds();
  test_data_type_accumulates();
  test_eci_excluded();
  test_eci_designators();
  test_end_of_data();
  test_eci_single_leading();
  test_numeric_groups();
  test_longest_numeric();
  test_kanji_and_truncation();

  if (failures) {
    fprintf(stderr, "decode payload: %d failure(s)\n", failures);
    return 1;
  }
  printf("decode payload: OK\n");
  return 0;
}
