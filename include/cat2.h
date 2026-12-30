#ifndef CAT2_H
#define CAT2_H

/* Table and decoder API for cat2.  The tables are shared with the cat2 tree
   (cat2/tables.c) and are static here so the single-file z/OS build stays
   self-contained. */

#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CAT2_OUT_ASCII = 0,
    CAT2_OUT_EBCDIC = 1
} cat2_output_mode_t;

typedef enum {
    CAT2_ENC_UNKNOWN = 0,
    CAT2_ENC_ASCII,
    CAT2_ENC_EBCDIC,
    CAT2_ENC_UTF8,
    CAT2_ENC_DOUBLE_ASCII,
    CAT2_ENC_DOUBLE_EBCDIC,
    CAT2_ENC_BINARY
} cat2_encoding_t;

typedef struct {
    size_t total_bytes;
    size_t ascii_bytes;
    size_t ebcdic_bytes;
    size_t utf8_bytes;
    size_t double_ascii_bytes;
    size_t double_ebcdic_bytes;
    size_t invalid_bytes;
    size_t lines_processed;
    cat2_encoding_t dominant_encoding;
    double confidence;
} cat2_detect_stats_t;

typedef struct {
    cat2_output_mode_t out_mode;
    int out_fd;
    int raw_fd;
    size_t buffer_size;
} cat2_options_t;

/* Initialize default options */
void cat2_options_init(cat2_options_t *opts);

/* Process an open file descriptor, streaming converted output to opts->out_fd */
int cat2_process_fd(int fd, const cat2_options_t *opts, cat2_detect_stats_t *stats);

/* Process a named file */
int cat2_process_file(const char *path, const cat2_options_t *opts, cat2_detect_stats_t *stats);

/* Convert in-memory buffer to a dynamically allocated string buffer. The result
   is NUL terminated and never contains a NUL byte: bytes the detected codepage
   cannot represent become '.'. An empty input succeeds and yields an empty
   string (non-NULL). Free the result with free(). */
int cat2_convert_buffer(const unsigned char *src, size_t src_len,
                        unsigned char **out_buf, size_t *out_len,
                        const cat2_options_t *opts, cat2_detect_stats_t *stats);

/* Detect encoding distribution for a file */
int cat2_detect_file(const char *path, cat2_detect_stats_t *stats);

/* Detect encoding distribution for an in-memory buffer */
int cat2_detect_buffer(const unsigned char *buf, size_t len, cat2_detect_stats_t *stats);

/* Convert encoding enum to human readable string */
const char* cat2_encoding_name(cat2_encoding_t enc);

/* Translation tables (static: include this header from one translation unit). */
/*
 * Translation tables for IBM-1047 and its double-converted variants.
 *
 * cat2_a2e / cat2_e2a are the ISO-8859-1 <-> IBM-1047 conversion pair and the
 * single source of truth for the byte mappings. cat2_e2a[cat2_a2e[b]] == b for
 * every byte. Two deliberate deviations from the IBM table keep terminal output
 * useful: 0x15 (NL) converts to 0x0A, and Latin-1 0x85 maps to 0x25 so that
 * 0x85 -> 0x25 -> 0x85 survives.
 *
 * The print_* tables map a raw byte to the character cat2 shows for it, or to 0
 * when the byte has no ASCII representation. 0 is not a terminator: the decoder
 * replaces it with '.' and keeps the line in the same codepage.
 *
 *   print_ascii    = display(raw)                       ASCII input
 *   print_ebcdic   = display(e2a(raw))                  IBM-1047 input
 *   print_ascii2   = display(e2a(e2a(raw)))             ASCII, converted a2e twice
 *   print_ebcdic2  = display(e2a(a2e(a2e(raw))))        EBCDIC, converted e2a twice
 *
 * display() keeps printable ASCII, the standard whitespace controls and ESC, so
 * ANSI sequences survive. print_ascii2 and print_ebcdic2 are compositions rather
 * than hand-written tables: that is what makes double-converted input decodable.
 */

/* ISO-8859-1 to IBM-1047 EBCDIC */
static const unsigned char cat2_a2e[256] = {
    0   , 0x01, 0x02, 0x03, '7' , '-' , '.' , '/' ,
    0x16, 0x05, 0x15, '\v', '\f', '\r', 0x0e, 0x0f,
    0x10, 0x11, 0x12, 0x13, '<' , '=' , '2' , '&' ,
    0x18, 0x19, '?' , '\'', 0x1c, 0x1d, 0x1e, 0x1f,
    '@' , 'Z' , 0x7f, '{' , '[' , 'l' , 'P' , '}' ,
    'M' , ']' , '\\', 'N' , 'k' , '`' , 'K' , 'a' ,
    0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7,
    0xf8, 0xf9, 'z' , '^' , 'L' , '~' , 'n' , 'o' ,
    '|' , 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
    0xc8, 0xc9, 0xd1, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6,
    0xd7, 0xd8, 0xd9, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6,
    0xe7, 0xe8, 0xe9, 0xad, 0xe0, 0xbd, '_' , 'm' ,
    'y' , 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96,
    0x97, 0x98, 0x99, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6,
    0xa7, 0xa8, 0xa9, 0xc0, 'O' , 0xd0, 0xa1, '\a',
    ' ' , '!' , '"' , '#' , '$' , '%' , 0x06, 0x17,
    '(' , ')' , '*' , '+' , ',' , '\t', '\n', '\x1b',
    '0' , '1' , 0x1a, '3' , '4' , '5' , '6' , '\b',
    '8' , '9' , ':' , ';' , 0x04, 0x14, '>' , 0xff,
    'A' , 0xaa, 'J' , 0xb1, 0x9f, 0xb2, 'j' , 0xb5,
    0xbb, 0xb4, 0x9a, 0x8a, 0xb0, 0xca, 0xaf, 0xbc,
    0x90, 0x8f, 0xea, 0xfa, 0xbe, 0xa0, 0xb6, 0xb3,
    0x9d, 0xda, 0x9b, 0x8b, 0xb7, 0xb8, 0xb9, 0xab,
    'd' , 'e' , 'b' , 'f' , 'c' , 'g' , 0x9e, 'h' ,
    't' , 'q' , 'r' , 's' , 'x' , 'u' , 'v' , 'w' ,
    0xac, 'i' , 0xed, 0xee, 0xeb, 0xef, 0xec, 0xbf,
    0x80, 0xfd, 0xfe, 0xfb, 0xfc, 0xba, 0xae, 'Y' ,
    'D' , 'E' , 'B' , 'F' , 'C' , 'G' , 0x9c, 'H' ,
    'T' , 'Q' , 'R' , 'S' , 'X' , 'U' , 'V' , 'W' ,
    0x8c, 'I' , 0xcd, 0xce, 0xcb, 0xcf, 0xcc, 0xe1,
    'p' , 0xdd, 0xde, 0xdb, 0xdc, 0x8d, 0x8e, 0xdf
};

/* IBM-1047 EBCDIC to ISO-8859-1 */
static const unsigned char cat2_e2a[256] = {
    0   , 0x01, 0x02, 0x03, 0x9c, '\t', 0x86, 0x7f,
    0x97, 0x8d, 0x8e, '\v', '\f', '\r', 0x0e, 0x0f,
    0x10, 0x11, 0x12, 0x13, 0x9d, '\n', '\b', 0x87,
    0x18, 0x19, 0x92, 0x8f, 0x1c, 0x1d, 0x1e, 0x1f,
    0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x17, '\x1b',
    0x88, 0x89, 0x8a, 0x8b, 0x8c, 0x05, 0x06, '\a',
    0x90, 0x91, 0x16, 0x93, 0x94, 0x95, 0x96, 0x04,
    0x98, 0x99, 0x9a, 0x9b, 0x14, 0x15, 0x9e, 0x1a,
    ' ' , 0xa0, 0xe2, 0xe4, 0xe0, 0xe1, 0xe3, 0xe5,
    0xe7, 0xf1, 0xa2, '.' , '<' , '(' , '+' , '|' ,
    '&' , 0xe9, 0xea, 0xeb, 0xe8, 0xed, 0xee, 0xef,
    0xec, 0xdf, '!' , '$' , '*' , ')' , ';' , '^' ,
    '-' , '/' , 0xc2, 0xc4, 0xc0, 0xc1, 0xc3, 0xc5,
    0xc7, 0xd1, 0xa6, ',' , '%' , '_' , '>' , '?' ,
    0xf8, 0xc9, 0xca, 0xcb, 0xc8, 0xcd, 0xce, 0xcf,
    0xcc, '`' , ':' , '#' , '@' , '\'', '=' , '"' ,
    0xd8, 'a' , 'b' , 'c' , 'd' , 'e' , 'f' , 'g' ,
    'h' , 'i' , 0xab, 0xbb, 0xf0, 0xfd, 0xfe, 0xb1,
    0xb0, 'j' , 'k' , 'l' , 'm' , 'n' , 'o' , 'p' ,
    'q' , 'r' , 0xaa, 0xba, 0xe6, 0xb8, 0xc6, 0xa4,
    0xb5, '~' , 's' , 't' , 'u' , 'v' , 'w' , 'x' ,
    'y' , 'z' , 0xa1, 0xbf, 0xd0, '[' , 0xde, 0xae,
    0xac, 0xa3, 0xa5, 0xb7, 0xa9, 0xa7, 0xb6, 0xbc,
    0xbd, 0xbe, 0xdd, 0xa8, 0xaf, ']' , 0xb4, 0xd7,
    '{' , 'A' , 'B' , 'C' , 'D' , 'E' , 'F' , 'G' ,
    'H' , 'I' , 0xad, 0xf4, 0xf6, 0xf2, 0xf3, 0xf5,
    '}' , 'J' , 'K' , 'L' , 'M' , 'N' , 'O' , 'P' ,
    'Q' , 'R' , 0xb9, 0xfb, 0xfc, 0xf9, 0xfa, 0xff,
    '\\', 0xf7, 'S' , 'T' , 'U' , 'V' , 'W' , 'X' ,
    'Y' , 'Z' , 0xb2, 0xd4, 0xd6, 0xd2, 0xd3, 0xd5,
    '0' , '1' , '2' , '3' , '4' , '5' , '6' , '7' ,
    '8' , '9' , 0xb3, 0xdb, 0xdc, 0xd9, 0xda, 0x9f
};

/* ASCII printable output table */
static const unsigned char cat2_print_ascii[256] = {
    0   , 0   , 0   , 0   , 0   , 0   , 0   , '\a',
    '\b', '\t', '\n', '\v', '\f', '\r', 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , '\x1b', 0   , 0   , 0   , 0   ,
    ' ' , '!' , '"' , '#' , '$' , '%' , '&' , '\'',
    '(' , ')' , '*' , '+' , ',' , '-' , '.' , '/' ,
    '0' , '1' , '2' , '3' , '4' , '5' , '6' , '7' ,
    '8' , '9' , ':' , ';' , '<' , '=' , '>' , '?' ,
    '@' , 'A' , 'B' , 'C' , 'D' , 'E' , 'F' , 'G' ,
    'H' , 'I' , 'J' , 'K' , 'L' , 'M' , 'N' , 'O' ,
    'P' , 'Q' , 'R' , 'S' , 'T' , 'U' , 'V' , 'W' ,
    'X' , 'Y' , 'Z' , '[' , '\\', ']' , '^' , '_' ,
    '`' , 'a' , 'b' , 'c' , 'd' , 'e' , 'f' , 'g' ,
    'h' , 'i' , 'j' , 'k' , 'l' , 'm' , 'n' , 'o' ,
    'p' , 'q' , 'r' , 's' , 't' , 'u' , 'v' , 'w' ,
    'x' , 'y' , 'z' , '{' , '|' , '}' , '~' , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   
};

/* EBCDIC printable output table (maps input EBCDIC to ASCII printable) */
static const unsigned char cat2_print_ebcdic[256] = {
    0   , 0   , 0   , 0   , 0   , '\t', 0   , 0   ,
    0   , 0   , 0   , '\v', '\f', '\r', 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , '\n', '\b', 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , '\n', 0   , '\x1b',
    0   , 0   , 0   , 0   , 0   , 0   , 0   , '\a',
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    ' ' , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , '.' , '<' , '(' , '+' , '|' ,
    '&' , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , '!' , '$' , '*' , ')' , ';' , '^' ,
    '-' , '/' , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , ',' , '%' , '_' , '>' , '?' ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , '`' , ':' , '#' , '@' , '\'', '=' , '"' ,
    0   , 'a' , 'b' , 'c' , 'd' , 'e' , 'f' , 'g' ,
    'h' , 'i' , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 'j' , 'k' , 'l' , 'm' , 'n' , 'o' , 'p' ,
    'q' , 'r' , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , '~' , 's' , 't' , 'u' , 'v' , 'w' , 'x' ,
    'y' , 'z' , 0   , 0   , 0   , '[' , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , ']' , 0   , 0   ,
    '{' , 'A' , 'B' , 'C' , 'D' , 'E' , 'F' , 'G' ,
    'H' , 'I' , 0   , 0   , 0   , 0   , 0   , 0   ,
    '}' , 'J' , 'K' , 'L' , 'M' , 'N' , 'O' , 'P' ,
    'Q' , 'R' , 0   , 0   , 0   , 0   , 0   , 0   ,
    '\\', 0   , 'S' , 'T' , 'U' , 'V' , 'W' , 'X' ,
    'Y' , 'Z' , 0   , 0   , 0   , 0   , 0   , 0   ,
    '0' , '1' , '2' , '3' , '4' , '5' , '6' , '7' ,
    '8' , '9' , 0   , 0   , 0   , 0   , 0   , 0   
};

/* Double-converted ASCII (a2e) printable output table */
static const unsigned char cat2_print_ascii2[256] = {
    0   , 0   , 0   , 0   , 0   , 0   , 'f' , '"' ,
    'p' , 0   , 0   , '\v', '\f', '\r', 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 'g' ,
    0   , 0   , 'k' , 0   , 0   , 0   , 0   , 0   ,
    0   , 'a' , 'b' , 'c' , 'd' , 'e' , 0   , 0   ,
    'h' , 'i' , 0   , 0   , 0   , '\t', 0   , 0   ,
    0   , 'j' , '\b', 'l' , 'm' , 'n' , 'o' , 0   ,
    'q' , 'r' , 0   , 0   , 0   , '\n', 0   , 0   ,
    0   , 0   , 'S' , 'U' , '\\', 0   , 'T' , 'V' ,
    'X' , '1' , 's' , 0   , 0   , 0   , 0   , '@' ,
    0   , 'Z' , 0   , 0   , 'Y' , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , ';' ,
    0   , '\a', 'B' , 'D' , '{' , 'A' , 'C' , 'E' ,
    'G' , 'J' , 'w' , 0   , 0   , '^' , 0   , 0   ,
    '8' , 'I' , 0   , 0   , 'H' , 0   , 0   , 0   ,
    0   , '-' , 0   , 0   , ' ' , '\x1b', 0   , 0   ,
    'Q' , '/' , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , '0' , 0   , 0   , 0   ,
    0   , 0   , ',' , '%' , '_' , '>' , '?' , 0   ,
    0   , 0   , 0   , 0   , 'W' , 0   , 'F' , 'u' ,
    0   , '=' , 0   , 0   , 0   , 0   , 0   , 0   ,
    '`' , ':' , '~' , 0   , '}' , '$' , 0   , 0   ,
    0   , 't' , 'v' , 0   , 'z' , 'x' , 0   , 0   ,
    ']' , 0   , 0   , 'y' , 0   , ')' , 0   , 'P' ,
    '#' , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , '[' , '4' , '6' , '2' , '3' , '5' ,
    '\'', 0   , '.' , '<' , '(' , '+' , '|' , '&' ,
    0   , 0   , 0   , 0   , 0   , '9' , 0   , 0   ,
    '*' , '7' , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , '!' , 0   , 'M' , 'O' , 'K' , 'L' , 'N' ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 'R' , 0   , 0   
};

/* Double-converted EBCDIC (e22a) printable output table */
static const unsigned char cat2_print_ebcdic2[256] = {
    0   , 0   , 0   , 0   , '7' , '-' , '.' , '/' ,
    0   , 0   , 0   , '\v', '\f', '\r', 0   , 0   ,
    0   , 0   , 0   , 0   , '<' , '=' , '2' , '&' ,
    0   , 0   , '?' , '\'', 0   , 0   , 0   , 0   ,
    '@' , 'Z' , 0   , '{' , '[' , 'l' , 'P' , '}' ,
    'M' , ']' , '\\', 'N' , 'k' , '`' , 'K' , 'a' ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 'z' , '^' , 'L' , '~' , 'n' , 'o' ,
    '|' , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , '_' , 'm' ,
    'y' , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 'O' , 0   , 0   , '\a',
    ' ' , '!' , '"' , '#' , '$' , '%' , 0   , 0   ,
    '(' , ')' , '*' , '+' , ',' , '\t', '\n', '\x1b',
    '0' , '1' , 0   , '3' , '4' , '5' , '6' , '\b',
    '8' , '9' , ':' , ';' , 0   , 0   , '>' , 0   ,
    'A' , 0   , 'J' , 0   , 0   , 0   , 'j' , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 0   ,
    'd' , 'e' , 'b' , 'f' , 'c' , 'g' , 0   , 'h' ,
    't' , 'q' , 'r' , 's' , 'x' , 'u' , 'v' , 'w' ,
    0   , 'i' , 0   , 0   , 0   , 0   , 0   , 0   ,
    0   , 0   , 0   , 0   , 0   , 0   , 0   , 'Y' ,
    'D' , 'E' , 'B' , 'F' , 'C' , 'G' , 0   , 'H' ,
    'T' , 'Q' , 'R' , 'S' , 'X' , 'U' , 'V' , 'W' ,
    0   , 'I' , 0   , 0   , 0   , 0   , 0   , 0   ,
    'p' , 0   , 0   , 0   , 0   , 0   , 0   , 0   
};

/* Invalid byte fallback. Keep the ASCII and EBCDIC line boundaries so a binary
   prefix does not consume the text that follows it. */
static const unsigned char cat2_print_invalid[256] = {
    '.',  '.',  '.',  '.',  '.',  0,    '.',  0,    
    0,    0,    '\n',  0,    0,    0,    '.',  '.',
    '.',  '.',  '.',  '.',  '.',  '\n',  0,    '.',
    '.',  '.',  '.',  '.',  '.',  '.',  '.',  '.',
    0,    0,    0,    0,    0,    0,    '\n',  0,
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    0,    0,    0,    0,    0,    0,    
    '.',  0,    0,    0,    0,    0,    0,    0,    
    0,    0,    '.',  '.',  '.',  '.',  '.',  '.',  
    '.',  0,    0,    0,    0,    0,    0,    0,    
    0,    0,    '.',  '.',  '.',  '.',  '.',  '.',  
    '.',  0,    0,    0,    0,    0,    0,    0,    
    0,    0,    '.',  '.',  '.',  0,    '.',  '.',  
    '.',  '.',  '.',  '.',  '.',  '.',  '.',  '.',  
    '.',  '.',  '.',  '.',  '.',  0,    '.',  '.',  
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    '.',  '.',  '.',  '.',  '.',  '.',  
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    '.',  '.',  '.',  '.',  '.',  '.',  
    0,    '.',  0,    0,    0,    0,    0,    0,    
    0,    0,    '.',  '.',  '.',  '.',  '.',  '.',  
    0,    0,    0,    0,    0,    0,    0,    0,    
    0,    0,    '.',  '.',  '.',  '.',  '.',  '.'
};

/* Character preference scoring for tie-breaking */
static const unsigned char cat2_preference[256] = {
    0,    0,    0,    0,    0,    0,    0,    1, 
    1,    4,    4,    1,    1,    4,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    4,    2,    2,    2,    2,    2,    2,    2, 
    2,    2,    2,    2,    2,    2,    2,    2, 
    3,    3,    3,    3,    3,    3,    3,    3, 
    3,    3,    2,    2,    2,    2,    2,    2, 
    2,    5,    5,    5,    5,    5,    5,    5, 
    5,    5,    5,    5,    5,    5,    5,    5, 
    5,    5,    5,    5,    5,    5,    5,    5, 
    5,    5,    5,    2,    2,    2,    2,    2, 
    2,    5,    5,    5,    5,    5,    5,    5, 
    5,    5,    5,    5,    5,    5,    5,    5, 
    5,    5,    5,    5,    5,    5,    5,    5, 
    5,    5,    5,    2,    2,    2,    2,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0, 
    0,    0,    0,    0,    0,    0,    0,    0
};

#ifdef __cplusplus
}
#endif

#endif /* CAT2_H */
