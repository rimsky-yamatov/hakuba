/* hk.h - shared declarations for the Hakuba compiler */
#ifndef HK_H
#define HK_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raicho.h"

#define HK_VERSION "0.1.0"

/* ------------------------------------------------------------------ util */

typedef struct Loc {
  const char *file;
  int line, col;
} Loc;

void *xmalloc(size_t n);
void *xcalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Diagnostics: the first error aborts compilation. */
void hk_error(Loc loc, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
void hk_warn(Loc loc, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
extern int hk_warnings;

/* Growable arrays. */
#define VEC_PUSH(v, x)                                                         \
  do {                                                                         \
    if ((v).n == (v).cap) {                                                    \
      (v).cap = (v).cap ? (v).cap * 2 : 4;                                     \
      (v).p = xrealloc((v).p, sizeof(*(v).p) * (size_t)(v).cap);               \
    }                                                                          \
    (v).p[(v).n++] = (x);                                                      \
  } while (0)

char *read_file(const char *path, size_t *len);

#endif /* HK_H */
