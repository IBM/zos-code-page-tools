/**********************************************************************
 * Copyright 2022 IBM Corp.
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing,
 *  software distributed under the License is distributed on an
 *  "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND,
 *  either express or implied. See the License for the specific
 *  language governing permissions and limitations under the
 *  License.
 *
 * -----------------------------------------------------------------
 *
 * Disclaimer of Warranties:
 *
 *   The following enclosed code is sample code created by IBM
 *   Corporation.  This sample code is not part of any standard
 *   IBM product and is provided to you solely for the purpose
 *   of assisting you in the development of your applications.
 *   The code is provided "AS IS", without warranty of any kind.
 *   IBM shall not be liable for any damages arising out of your
 *   use of the sample code, even if they have been advised of
 *   the possibility of such damages.
 *
 * -----------------------------------------------------------------
 *
 *  Program: cat2
 *
 *  Purpose: print a stream or files with automatic per-line conversion of
 *  mixed ASCII, EBCDIC, UTF-8, and double-converted text.
 *
 *  Syntax: cat2 [options ...] [files ...]
 *
 */
#define _XOPEN_SOURCE 600
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Version string: defaults to "dev" and is overridden at build time via
 * -DZOSCPT_VERSION="..." (see tools.mak: ZOSCPT_VERSION, with git
 * describe / dev-<timestamp> fallback). */
#ifndef ZOSCPT_VERSION
#define ZOSCPT_VERSION "dev"
#endif

#include "cat2.h"

#if __MVS__
#include <_Nascii.h>
#endif

#define TAB_COUNT 5
#define SLIDE_WIDTH 4096

enum {
    TAB_ASCII = 0,
    TAB_EBCDIC = 1,
    TAB_ASCII2 = 2,
    TAB_EBCDIC2 = 3,
    TAB_INVALID = 4
};

static const unsigned char* g_tables[TAB_COUNT] = {
    cat2_print_ascii,
    cat2_print_ebcdic,
    cat2_print_ascii2,
    cat2_print_ebcdic2,
    cat2_print_invalid
};

static inline void unblock(int fd) {
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static inline void block(int fd) {
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
}

static int write_all(int fd, const unsigned char *buf, size_t len);

void cat2_options_init(cat2_options_t *opts) {
    if (!opts) return;
    opts->out_mode = CAT2_OUT_ASCII;
    opts->out_fd = 1;
    opts->raw_fd = -1;
    opts->buffer_size = SLIDE_WIDTH;
}

const char* cat2_encoding_name(cat2_encoding_t enc) {
    switch (enc) {
        case CAT2_ENC_ASCII: return "ASCII";
        case CAT2_ENC_EBCDIC: return "IBM-1047 (EBCDIC)";
        case CAT2_ENC_UTF8: return "UTF-8";
        case CAT2_ENC_DOUBLE_ASCII: return "Double-Converted ASCII (a2e)";
        case CAT2_ENC_DOUBLE_EBCDIC: return "Double-Converted EBCDIC (e22a)";
        case CAT2_ENC_BINARY: return "Binary / Invalid";
        default: return "Unknown";
    }
}

/* UTF-8 length validation. Returns valid UTF-8 sequence byte length, or 0 if invalid. */
static size_t validate_utf8_char(const unsigned char *s, size_t max_len) {
    if (max_len == 0) return 0;
    unsigned char c = s[0];
    if (c < 0x80) {
        return (c >= 0x20 || c == '\n' || c == '\r' || c == '\t' || c == '\a' ||
                c == '\b' || c == '\v' || c == '\f' || c == '\x1b') ? 1 : 0;
    }
    if ((c & 0xE0) == 0xC0) {
        if (max_len < 2) return 0;
        if ((s[1] & 0xC0) != 0x80) return 0;
        if (c < 0xC2) return 0; /* Overlong */
        return 2;
    }
    if ((c & 0xF0) == 0xE0) {
        if (max_len < 3) return 0;
        if ((s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) return 0;
        if (c == 0xE0 && s[1] < 0xA0) return 0; /* Overlong */
        if (c == 0xED && s[1] >= 0xA0) return 0; /* UTF-16 surrogate */
        return 3;
    }
    if ((c & 0xF8) == 0xF0) {
        if (c > 0xF4) return 0; /* Above U+10FFFF */
        if (max_len < 4) return 0;
        if ((s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) return 0;
        if (c == 0xF0 && s[1] < 0x90) return 0; /* Overlong */
        if (c == 0xF4 && s[1] >= 0x90) return 0; /* Above U+10FFFF */
        return 4;
    }
    return 0;
}

/* One candidate decode of the front of the window.
   len      bytes to emit: through the line break this candidate recognises, or
            to the end of the window. This is the whole line, so the rest of it
            keeps this codepage even when a byte is unrepresentable.
   good     length of the readable prefix. A byte no text line normally contains
            ends the prefix but not the line.
   score    summed preference over that prefix.
   cls      how far the candidate got: 2 read a clean line or all remaining
            input, 1 ran out of window, 0 hit a byte it cannot read. */
typedef struct {
    size_t len;
    size_t good;
    unsigned int score;
    int newline;
    size_t truncated; /* bytes held back: an incomplete UTF-8 sequence */
    int cls;
} span_t;

/* Length of an incomplete but so far valid UTF-8 sequence at s, 0 if none. */
static size_t utf8_truncated_len(const unsigned char *s, size_t n) {
    if (n == 0) return 0;
    unsigned char c = s[0];
    size_t need;
    if ((c & 0xE0) == 0xC0) need = 2;
    else if ((c & 0xF0) == 0xE0) need = 3;
    else if ((c & 0xF8) == 0xF0) need = 4;
    else return 0;
    if (n >= need) return 0; /* Complete but invalid for another reason */
    for (size_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
    }
    return n;
}

/* A byte that a text line does not normally contain: NUL, or a control other
   than tab, newline, carriage return and ESC. */
static int byte_suspect(unsigned char c) {
    if (c == 0) return 1;
    if (c >= 0x20) return 0;
    if (c == '\t' || c == '\n' || c == '\r' || c == '\x1b') return 0;
    return 1;
}

/* Measure the display span of one transformed buffer. */
static span_t measure_table_span(const unsigned char *transformed, size_t count) {
    span_t s = {0, 0, 0, 0, 0, 0};
    int good_done = 0;
    while (s.len < count) {
        unsigned char c = transformed[s.len];
        if (!good_done) {
            if (byte_suspect(c)) {
                good_done = 1;
            } else {
                s.good++;
                s.score += cat2_preference[c];
            }
        }
        s.len++;
        if (c == '\n') {
            s.newline = 1;
            break;
        }
    }
    return s;
}

/* Scan a UTF-8 run in the raw input buffer. */
static span_t measure_utf8_run(const unsigned char *raw, size_t count) {
    span_t s = {0, 0, 0, 0, 0, 0};
    while (s.len < count) {
        size_t ulen = validate_utf8_char(raw + s.len, count - s.len);
        if (ulen == 0) {
            s.truncated = utf8_truncated_len(raw + s.len, count - s.len);
            break;
        }
        if (ulen == 1) {
            s.score += cat2_preference[raw[s.len]];
            s.len++;
            if (raw[s.len - 1] == '\n') {
                s.newline = 1;
                break;
            }
        } else {
            s.score += (unsigned int)(ulen * 4); /* Valid multi-byte UTF-8 */
            s.len += ulen;
        }
    }
    s.good = s.len;
    return s;
}

/* Classify how far a candidate got: it either read a whole line or consumed
   everything that was left (2), ran out of window (1), or hit a byte it cannot
   read (0). A candidate that reads nothing has no class at all. */
static int span_class(const span_t *s, size_t count, int eof) {
    if (s->good == 0) return 0;
    if (s->newline && s->good == s->len) return 2; /* clean line, ended properly */
    if (s->good == count && eof) return 2;         /* whole remaining input */
    if (s->good < s->len) return 0;                /* ran into an unreadable byte */
    return 1;
}

/* The more complete candidate wins, then the one that read further down the
   line, then one that ended on a line break, then the higher preference score,
   then the longer body. */
static int candidate_better(const span_t *cand, const span_t *best) {
    if (cand->len == 0) return 0;
    if (best->len == 0) return 1;
    if (cand->cls != best->cls) return cand->cls > best->cls;
    if (cand->good != best->good) return cand->good > best->good;
    if (cand->newline != best->newline) return cand->newline > best->newline;
    if (cand->score != best->score) return cand->score > best->score;
    return cand->len > best->len;
}

/* Incremental state used to decide when a streamed line is unambiguous enough
   to emit. A clean complete candidate can be emitted once no same-or-higher
   tier candidate is still active. Double-converted candidates are a lower tier
   so ordinary ASCII and EBCDIC lines do not wait for a whole window. */
typedef enum {
    SCAN_ACTIVE = 0,
    SCAN_COMPLETE,
    SCAN_BROKEN,
    SCAN_IGNORED
} scan_state_t;

typedef struct {
    unsigned char tab[TAB_COUNT];
    struct {
        int resolved;
        int complete;
        int has_multibyte;
        size_t need;
        size_t have;
        unsigned char seq[4];
    } utf8;
    size_t pos;
} stream_scan_t;

static void stream_scan_reset(stream_scan_t *sc) {
    for (int t = 0; t < TAB_COUNT; t++) {
        sc->tab[t] = (t == TAB_INVALID) ? SCAN_IGNORED : SCAN_ACTIVE;
    }
    memset(&sc->utf8, 0, sizeof(sc->utf8));
    sc->pos = 0;
}

static void stream_scan_table_byte(stream_scan_t *sc, int t, unsigned char raw) {
    if (sc->tab[t] != SCAN_ACTIVE) return;
    unsigned char c = g_tables[t][raw];
    if (byte_suspect(c)) {
        sc->tab[t] = SCAN_BROKEN;
    } else if (c == '\n') {
        sc->tab[t] = SCAN_COMPLETE;
    }
}

static void stream_scan_utf8_byte(stream_scan_t *sc, unsigned char c) {
    size_t need;
    if (sc->utf8.resolved) return;

    if (sc->utf8.have > 0) {
        if ((c & 0xC0) != 0x80) {
            sc->utf8.resolved = 1;
            return;
        }
        sc->utf8.seq[sc->utf8.have++] = c;
        if (sc->utf8.have < sc->utf8.need) return;
        if (validate_utf8_char(sc->utf8.seq, sc->utf8.need) == sc->utf8.need) {
            sc->utf8.have = 0;
            sc->utf8.need = 0;
        } else {
            sc->utf8.resolved = 1;
        }
        return;
    }

    if (c < 0x80) {
        if (validate_utf8_char(&c, 1) != 1) {
            sc->utf8.resolved = 1;
        } else if (c == '\n') {
            sc->utf8.resolved = 1;
            sc->utf8.complete = sc->utf8.has_multibyte;
        }
        return;
    }

    /* Match utf8_truncated_len(): an incomplete sequence is active until its
       remaining bytes arrive, even when the completed sequence will be invalid. */
    if ((c & 0xE0) == 0xC0) need = 2;
    else if ((c & 0xF0) == 0xE0) need = 3;
    else if ((c & 0xF8) == 0xF0) need = 4;
    else {
        sc->utf8.resolved = 1;
        return;
    }
    sc->utf8.seq[0] = c;
    sc->utf8.have = 1;
    sc->utf8.need = need;
    sc->utf8.has_multibyte = 1;
}

static void stream_scan_byte(stream_scan_t *sc, unsigned char raw) {
    for (int t = 0; t < TAB_INVALID; t++) {
        stream_scan_table_byte(sc, t, raw);
    }
    stream_scan_utf8_byte(sc, raw);
    sc->pos++;
}

static int stream_scan_ready(const stream_scan_t *sc) {
    int complete1 = sc->tab[TAB_ASCII] == SCAN_COMPLETE ||
                    sc->tab[TAB_EBCDIC] == SCAN_COMPLETE ||
                    sc->utf8.complete;
    int active1 = sc->tab[TAB_ASCII] == SCAN_ACTIVE ||
                  sc->tab[TAB_EBCDIC] == SCAN_ACTIVE ||
                  (!sc->utf8.resolved && sc->utf8.has_multibyte);
    int complete2 = sc->tab[TAB_ASCII2] == SCAN_COMPLETE ||
                    sc->tab[TAB_EBCDIC2] == SCAN_COMPLETE;
    int active2 = sc->tab[TAB_ASCII2] == SCAN_ACTIVE ||
                  sc->tab[TAB_EBCDIC2] == SCAN_ACTIVE;

    if (complete1) return !active1;
    if (complete2) return !active1 && !active2;
    return 0;
}

typedef struct {
    size_t offset;
    size_t count;
    unsigned char *raw;
    unsigned char *buffers[TAB_COUNT];
    unsigned char *storage;
    size_t capacity;
    int eof;
} slide_buffer_t;

static int slide_buffer_init(slide_buffer_t *sb, size_t capacity) {
    sb->capacity = capacity > 0 ? capacity : SLIDE_WIDTH;
    sb->offset = 0;
    sb->count = 0;
    sb->eof = 0;
    sb->storage = (unsigned char*)malloc((TAB_COUNT + 1) * (sb->capacity + 16));
    if (!sb->storage) return -1;
    
    unsigned char *p = sb->storage;
    sb->raw = p;
    p += (sb->capacity + 16);
    for (int i = 0; i < TAB_COUNT; i++) {
        sb->buffers[i] = p;
        p += (sb->capacity + 16);
    }
    return 0;
}

static void slide_buffer_free(slide_buffer_t *sb) {
    if (sb->storage) {
        free(sb->storage);
        sb->storage = NULL;
    }
}

static void slide_buffer_compact(slide_buffer_t *sb) {
    if (sb->offset == 0) return;
    if (sb->count > 0) {
        memmove(sb->raw, sb->raw + sb->offset, sb->count);
        for (int i = 0; i < TAB_COUNT; i++) {
            memmove(sb->buffers[i], sb->buffers[i] + sb->offset, sb->count);
            sb->buffers[i][sb->count] = 0;
        }
    }
    sb->offset = 0;
}

static void slide_buffer_refill(int fd, const unsigned char *mem_src, size_t mem_len, size_t *mem_pos,
                                slide_buffer_t *sb, int *raw_fd) {
    slide_buffer_compact(sb);

    if (sb->eof || sb->count >= sb->capacity) return;

    size_t needed = sb->capacity - sb->count;
    ssize_t rc = 0;

    if (fd >= 0) {
        /* The caller only refills when it needs more bytes to make a decision.
           Wait for data instead of treating a short read as end of input. */
        for (;;) {
            block(fd);
            ssize_t r = read(fd, sb->raw + sb->count, needed);
            unblock(fd);
            if (r > 0) {
                rc = r;
                break;
            }
            if (r == 0) {
                sb->eof = 1;
                break;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd;
                pfd.fd = fd;
                pfd.events = POLLIN;
                pfd.revents = 0;
                int pr;
                do {
                    pr = poll(&pfd, 1, -1);
                } while (pr < 0 && errno == EINTR);
                if (pr < 0) {
                    sb->eof = 1;
                    break;
                }
                continue;
            }
            sb->eof = 1;
            break;
        }

        if (rc > 0 && raw_fd && *raw_fd >= 0) {
            if (write_all(*raw_fd, sb->raw + sb->count, (size_t)rc) < 0) {
                int err = errno;
                fprintf(stderr, "warning: write to log file failed: %s\n",
                        strerror(err));
                close(*raw_fd);
                *raw_fd = -1;
            }
        }
    } else if (mem_src && mem_pos) {
        if (*mem_pos >= mem_len) {
            sb->eof = 1;
            return;
        }
        size_t avail = mem_len - *mem_pos;
        rc = (ssize_t)(avail < needed ? avail : needed);
        memcpy(sb->raw + sb->count, mem_src + *mem_pos, (size_t)rc);
        *mem_pos += (size_t)rc;
        if (*mem_pos >= mem_len) sb->eof = 1;
    } else {
        sb->eof = 1;
        return;
    }

    if (rc > 0) {
        size_t start = sb->count;
        size_t n = (size_t)rc;
        for (int t = 0; t < TAB_COUNT; t++) {
            const unsigned char *tbl = g_tables[t];
            for (size_t k = 0; k < n; k++) {
                sb->buffers[t][start + k] = tbl[sb->raw[start + k]];
            }
            sb->buffers[t][start + n] = 0;
        }
        sb->count += n;
    }
}

/* Decide what to emit for the front of the window.
   at_line_start is 0 while the current line is unfinished: the codepage chosen
   for that line then stays in force, so a long line cannot switch tables in the
   middle when the window slides. */
static void select_candidate(slide_buffer_t *sb, int at_line_start, int last_tab,
                             int last_is_utf8, int *best_tab_out,
                             span_t *best_span_out, int *is_utf8_out) {
    if (!at_line_start) {
        if (last_is_utf8) {
            span_t s = measure_utf8_run(sb->raw, sb->count);
            if (sb->eof) s.truncated = 0;
            if (s.len == 0 && s.truncated > 0 && !sb->eof) {
                /* The window ends in the middle of a UTF-8 sequence. Wait for
                   the rest instead of replacing it with a dot. */
                *best_tab_out = TAB_INVALID;
                *best_span_out = s;
                *is_utf8_out = 1;
                return;
            }
            if (s.len > 0) {
                *best_tab_out = TAB_INVALID;
                *best_span_out = s;
                *is_utf8_out = 1;
                return;
            }
            /* Invalid byte inside a UTF-8 line: finish the line as ASCII, which
               replaces bytes it cannot show with '.'. */
            span_t one = {1, 0, 0, 0, 0, 0};
            one.newline = sb->buffers[TAB_ASCII][0] == '\n';
            *best_tab_out = TAB_ASCII;
            *best_span_out = one;
            *is_utf8_out = 0;
            return;
        }
        if (last_tab >= 0 && last_tab < TAB_COUNT) {
            *best_tab_out = last_tab;
            *best_span_out = measure_table_span(sb->buffers[last_tab], sb->count);
            *is_utf8_out = 0;
            return;
        }
    }

    /* Table candidates: ASCII, EBCDIC, double-converted ASCII/EBCDIC, binary */
    span_t best = {0, 0, 0, 0, 0, 0};
    int best_tab = -1;
    for (int t = 0; t < TAB_COUNT; t++) {
        span_t s = measure_table_span(sb->buffers[t], sb->count);
        s.cls = span_class(&s, sb->count, sb->eof);
        if (candidate_better(&s, &best)) {
            best = s;
            best_tab = t;
        }
    }

    /* UTF-8 is measured on the raw bytes and only competes when the line really
       carries multi-byte characters. A sequence split by the window edge is held
       back and completed after the next refill. */
    span_t u = measure_utf8_run(sb->raw, sb->count);
    if (sb->eof) u.truncated = 0;
    int has_multibyte = 0;
    for (size_t i = 0; i < u.len + u.truncated; i++) {
        if (sb->raw[i] >= 0x80) {
            has_multibyte = 1;
            break;
        }
    }
    span_t u_cmp = u;
    u_cmp.len += u.truncated;
    u_cmp.good += u.truncated;
    u_cmp.score += (unsigned int)(4 * u.truncated);
    u_cmp.cls = span_class(&u_cmp, sb->count, sb->eof);
    if (has_multibyte && candidate_better(&u_cmp, &best)) {
        *best_tab_out = TAB_INVALID;
        *best_span_out = u; /* emit only complete sequences */
        *is_utf8_out = 1;
        return;
    }

    if (best_tab < 0) {
        /* Safety net: always make progress */
        *best_tab_out = TAB_INVALID;
        *best_span_out = measure_table_span(sb->buffers[TAB_INVALID], sb->count);
        if (best_span_out->len == 0) best_span_out->len = 1;
        *is_utf8_out = 0;
        return;
    }

    *best_tab_out = best_tab;
    *best_span_out = best;
    *is_utf8_out = 0;
}

static int write_all(int fd, const unsigned char *buf, size_t len) {
    while (len > 0) {
        ssize_t w = write(fd, buf, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        buf += (size_t)w;
        len -= (size_t)w;
    }
    return 0;
}

static int mem_append(unsigned char **mem_out, size_t *mem_out_len, size_t *mem_out_cap,
                      const unsigned char *src, size_t len) {
    while (*mem_out_len + len + 1 > *mem_out_cap) {
        size_t cap = (*mem_out_cap == 0) ? 4096 : (*mem_out_cap * 2);
        unsigned char *p = (unsigned char*)realloc(*mem_out, cap);
        if (!p) return -1;
        *mem_out = p;
        *mem_out_cap = cap;
    }
    memcpy(*mem_out + *mem_out_len, src, len);
    *mem_out_len += len;
    (*mem_out)[*mem_out_len] = 0;
    return 0;
}

/* Emit one decoded span. Bytes the chosen table cannot represent become '.',
   so a stray control or national byte never truncates the rest of the line. */
static int emit_span(const unsigned char *src, size_t len, cat2_output_mode_t mode,
                     int out_fd, unsigned char **mem_out, size_t *mem_out_len,
                     size_t *mem_out_cap) {
    unsigned char tr[SLIDE_WIDTH];
    while (len > 0) {
        size_t chunk = len < sizeof(tr) ? len : sizeof(tr);
        for (size_t i = 0; i < chunk; i++) {
            unsigned char c = src[i] ? src[i] : '.';
            tr[i] = (mode == CAT2_OUT_EBCDIC) ? cat2_a2e[c] : c;
        }
        if (out_fd >= 0 && write_all(out_fd, tr, chunk) < 0) return -1;
        if (mem_out && mem_out_len && mem_out_cap &&
            mem_append(mem_out, mem_out_len, mem_out_cap, tr, chunk) < 0) return -1;
        src += chunk;
        len -= chunk;
    }
    return 0;
}

static int process_core(int fd, const unsigned char *mem_src, size_t mem_src_len,
                        unsigned char **mem_out, size_t *mem_out_len,
                        cat2_options_t *opts, cat2_detect_stats_t *stats) {
    cat2_options_t def_opts;
    if (!opts) {
        cat2_options_init(&def_opts);
        opts = &def_opts;
    }

    if (stats) memset(stats, 0, sizeof(cat2_detect_stats_t));

    slide_buffer_t sb;
    if (slide_buffer_init(&sb, opts->buffer_size) < 0) return -1;

    size_t mem_pos = 0;
    size_t mem_out_cap = 0;
    int saved_flags = -1;
    if (mem_out && mem_out_len) {
        *mem_out = NULL;
        *mem_out_len = 0;
    }

    if (fd >= 0) {
        /* Read with O_NONBLOCK so a slow writer cannot park us mid-window, and
           restore the caller's flags before returning. */
        saved_flags = fcntl(fd, F_GETFL);
        if (saved_flags >= 0) fcntl(fd, F_SETFL, saved_flags | O_NONBLOCK);
    }

    slide_buffer_refill(fd, mem_src, mem_src_len, &mem_pos, &sb, &opts->raw_fd);

    int last_tab = -1;
    int last_is_utf8 = 0;
    int at_line_start = 1;
    stream_scan_t scan;
    stream_scan_reset(&scan);

    while (sb.count > 0) {
        int best_tab = TAB_INVALID;
        span_t span = {0, 0, 0, 0, 0, 0};
        int is_utf8 = 0;
        size_t full_count = sb.count;
        int full_eof = sb.eof;
        int have_commit = 0;

        if (fd >= 0 && at_line_start) {
            while (scan.pos < sb.count) {
                stream_scan_byte(&scan, sb.raw[scan.pos]);
                if (stream_scan_ready(&scan)) {
                    have_commit = 1;
                    break;
                }
            }
            if (!have_commit && !sb.eof && sb.count < sb.capacity) {
                slide_buffer_refill(fd, mem_src, mem_src_len, &mem_pos, &sb, &opts->raw_fd);
                continue;
            }
        }

        if (have_commit) {
            /* Decide on the shortest prefix that was safe to emit. Bytes after
               it belong to the next line and stay in the window. */
            sb.count = scan.pos;
            sb.eof = 0;
            select_candidate(&sb, at_line_start, last_tab, last_is_utf8,
                             &best_tab, &span, &is_utf8);
            sb.count = full_count;
            sb.eof = full_eof;
        } else {
            select_candidate(&sb, at_line_start, last_tab, last_is_utf8,
                             &best_tab, &span, &is_utf8);
        }

        if (span.len == 0) {
            if (!sb.eof && sb.count < sb.capacity) {
                slide_buffer_refill(fd, mem_src, mem_src_len, &mem_pos, &sb, &opts->raw_fd);
                continue;
            }
            /* Safety net for a truncated final sequence: always make progress. */
            span_t one = {1, 0, 0, 0, 0, 0};
            best_tab = TAB_INVALID;
            is_utf8 = 0;
            one.newline = sb.buffers[TAB_INVALID][0] == '\n';
            span = one;
        }

        const unsigned char *out_bytes = is_utf8 ? sb.raw : sb.buffers[best_tab];
        if (stats) {
            stats->total_bytes += span.len;
            if (is_utf8) {
                stats->utf8_bytes += span.len;
            } else {
                switch (best_tab) {
                    case TAB_ASCII: stats->ascii_bytes += span.len; break;
                    case TAB_EBCDIC: stats->ebcdic_bytes += span.len; break;
                    case TAB_ASCII2: stats->double_ascii_bytes += span.len; break;
                    case TAB_EBCDIC2: stats->double_ebcdic_bytes += span.len; break;
                    default: stats->invalid_bytes += span.len; break;
                }
            }
            for (size_t i = 0; i < span.len; i++) {
                if (out_bytes[i] == '\n') stats->lines_processed++;
            }
        }

        if (emit_span(out_bytes, span.len, opts->out_mode, opts->out_fd,
                      mem_out, mem_out_len, &mem_out_cap) < 0) {
            slide_buffer_free(&sb);
            if (fd >= 0 && saved_flags >= 0) fcntl(fd, F_SETFL, saved_flags);
            return -1;
        }

        sb.offset = span.len;
        sb.count = full_count - span.len;
        last_tab = best_tab;
        last_is_utf8 = is_utf8;
        at_line_start = span.newline;

        slide_buffer_compact(&sb);
        stream_scan_reset(&scan);

        if (!sb.eof && (sb.count == 0 || fd < 0)) {
            slide_buffer_refill(fd, mem_src, mem_src_len, &mem_pos, &sb, &opts->raw_fd);
        }
    }

    slide_buffer_free(&sb);
    if (fd >= 0 && saved_flags >= 0) fcntl(fd, F_SETFL, saved_flags);

    /* An empty input is a successful conversion to an empty string, not an error. */
    if (mem_out && mem_out_len && *mem_out == NULL) {
        if (mem_append(mem_out, mem_out_len, &mem_out_cap, (const unsigned char*)"", 0) < 0) {
            return -1;
        }
    }

    if (stats && stats->total_bytes > 0) {
        size_t max_b = stats->ascii_bytes;
        stats->dominant_encoding = CAT2_ENC_ASCII;

        if (stats->ebcdic_bytes > max_b) {
            max_b = stats->ebcdic_bytes;
            stats->dominant_encoding = CAT2_ENC_EBCDIC;
        }
        if (stats->utf8_bytes > max_b) {
            max_b = stats->utf8_bytes;
            stats->dominant_encoding = CAT2_ENC_UTF8;
        }
        if (stats->double_ascii_bytes > max_b) {
            max_b = stats->double_ascii_bytes;
            stats->dominant_encoding = CAT2_ENC_DOUBLE_ASCII;
        }
        if (stats->double_ebcdic_bytes > max_b) {
            max_b = stats->double_ebcdic_bytes;
            stats->dominant_encoding = CAT2_ENC_DOUBLE_EBCDIC;
        }
        if (stats->invalid_bytes > max_b) {
            max_b = stats->invalid_bytes;
            stats->dominant_encoding = CAT2_ENC_BINARY;
        }

        stats->confidence = ((double)max_b) / (double)stats->total_bytes;
    }

    return 0;
}

int cat2_process_fd(int fd, const cat2_options_t *opts, cat2_detect_stats_t *stats) {
    cat2_options_t local;
    if (opts) local = *opts;
    else cat2_options_init(&local);
    return process_core(fd, NULL, 0, NULL, NULL, &local, stats);
}

int cat2_process_file(const char *path, const cat2_options_t *opts, cat2_detect_stats_t *stats) {
    if (!path || strcmp(path, "-") == 0) {
        return cat2_process_fd(0, opts, stats);
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int rc = cat2_process_fd(fd, opts, stats);
    close(fd);
    return rc;
}

int cat2_convert_buffer(const unsigned char *src, size_t src_len,
                        unsigned char **out_buf, size_t *out_len,
                        const cat2_options_t *opts, cat2_detect_stats_t *stats) {
    if (!src || !out_buf || !out_len) return -1;
    cat2_options_t local_opts;
    if (opts) {
        local_opts = *opts;
    } else {
        cat2_options_init(&local_opts);
    }
    local_opts.out_fd = -1; /* Memory only */
    return process_core(-1, src, src_len, out_buf, out_len, &local_opts, stats);
}

int cat2_detect_buffer(const unsigned char *buf, size_t len, cat2_detect_stats_t *stats) {
    if (!buf || !stats) return -1;
    cat2_options_t opts;
    cat2_options_init(&opts);
    opts.out_fd = -1;
    return process_core(-1, buf, len, NULL, NULL, &opts, stats);
}

int cat2_detect_file(const char *path, cat2_detect_stats_t *stats) {
    if (!path || !stats) return -1;
    int fd = (strcmp(path, "-") == 0) ? 0 : open(path, O_RDONLY);
    if (fd < 0) return -1;
    cat2_options_t opts;
    cat2_options_init(&opts);
    opts.out_fd = -1;
    int rc = process_core(fd, NULL, 0, NULL, NULL, &opts, stats);
    if (fd != 0) close(fd);
    return rc;
}
int help(int argc, char **argv) {
  (void)argc;
  printf("\n\
Usage: %s [OPTION]... [FILE]...\n\
Concatenate FILE(s) to standard output in human readable form.\n\
\n\
With no FILE, or when FILE is -, read standard input.\n\
\n\
\n\
  -o [logfile]             save raw input to file [logfile]\n\
  -h, -help, --help        show this dialog (exit 0)\n\
  -a                       output in ASCII\n\
  -e                       output in EBCDIC\n\
  -2                       output in file descriptor 2 (stderr)\n\
  -V, --version            display version and exit 0\n\
\n\
Exit status: 0 success, 1 I/O error, 2 bad usage.\n\
\n\
Examples:\n\
  %s -o rawdata.txt f - g\n\
                           Convert f's contents, then standard input,\n\
                           then g's contents to terminal, input data saved in rawdata.txt.\n\
  %s\n\
                           Convert standard input to standard output.\n\
\n\
",
           argv[0], argv[0], argv[0]);
  return 0;
}

#if __MVS__
static int orig_conv_state;
#endif
static int ebcdic_out;
static int outfd = 1;
static int rawfd = -1;
#if __MVS__
static int __setfdccsid(int fd, int t_ccsid) {
  attrib_t attr;
  memset(&attr, 0, sizeof(attr));
  attr.att_filetagchg = 1;
  attr.att_filetag.ft_txtflag = (t_ccsid >> 16);
  attr.att_filetag.ft_ccsid = (t_ccsid & 0x0ffff);
  return __fchattr(fd, &attr, sizeof(attr));
}
#else
static int __setfdccsid(int fd, int t_ccsid) __attribute__((unused));
static int __setfdccsid(int fd, int t_ccsid) {
  (void)fd;
  (void)t_ccsid;
  return 0;
}
#endif

static int dofile(int fd) {
  cat2_options_t opts;
  cat2_options_init(&opts);
  opts.out_mode = ebcdic_out ? CAT2_OUT_EBCDIC : CAT2_OUT_ASCII;
  opts.out_fd = outfd;
  opts.raw_fd = rawfd;
  int rc = process_core(fd, NULL, 0, NULL, NULL, &opts, NULL);
  rawfd = opts.raw_fd;
  return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
  int rc = 0;
  int doneone = 0;
  ebcdic_out = 0;

#if __MVS__
  unsetenv("_BPXK_AUTOCVT");
  orig_conv_state = __ae_autoconvert_state(_CVTSTATE_OFF);
  __setfdccsid(0, 0x10000 + 819);
  __setfdccsid(1, 0x10000 + 819);
  __setfdccsid(2, 0x10000 + 819);
#endif
  if (argc > 1) {
    int end_of_options = 0;
    for (int i = 1; i < argc; ++i) {
      if (!end_of_options && !strcmp("--", argv[i])) {
        end_of_options = 1;
        continue;
      }
      if (!end_of_options && !strcmp("-e", argv[i])) {
        ebcdic_out = 1;
      } else if (!end_of_options && !strcmp("-a", argv[i])) {
        ebcdic_out = 0;
      } else if (!end_of_options && !strcmp("-2", argv[i])) {
        outfd = 2;
      } else if (!end_of_options &&
                 (!strcmp("-V", argv[i]) || !strcmp("--version", argv[i]))) {
        printf("cat2 %s\n", ZOSCPT_VERSION);
        return 0;
      } else if (!end_of_options &&
                 (!strcmp("--help", argv[i]) || !strcmp("-help", argv[i]) ||
                  !strcmp("-h", argv[i]))) {
        return help(argc, argv);
      } else if (!end_of_options && !strcmp("-o", argv[i])) {
        if ((i + 1) < argc) {
          ++i;
          if (rawfd != -1) {
            fprintf(stderr, "only one -o log file supported, ignoring %s\n",
                    argv[i]);
          } else {
            rawfd = open(argv[i], O_WRONLY | O_CREAT | O_APPEND,
                         S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
            if (-1 == rawfd) {
              int err = errno;
              fprintf(stderr, "errno %d on open %s : %s\n", err, argv[i],
                      strerror(err));
              return 1;
            }
          }
        } else {
          fprintf(stderr, "-o requires a log file argument\n");
          return 2;
        }
      } else if (!end_of_options && !strcmp("-", argv[i])) {
        if (dofile(0) != 0)
          rc = 1;
        doneone = 1;
      } else if (!end_of_options && argv[i][0] == '-' && argv[i][1] != '\0') {
        fprintf(stderr, "unknown option %s, see --help\n", argv[i]);
        if (rawfd != -1)
          close(rawfd);
        return 2;
      } else {
        int fd = open(argv[i], O_RDONLY);
        if (fd >= 0) {
          if (dofile(fd) != 0)
            rc = 1;
          doneone = 1;
          close(fd);
        } else {
          int err = errno;
          fprintf(stderr, "errno %d on open %s : %s\n", err, argv[i],
                  strerror(err));
          return 1;
        }
      }
    }
  }
  if (doneone == 0) {
    if (dofile(0) != 0)
      rc = 1;
  }
  if (rawfd != -1)
    close(rawfd);
  return rc;
}

