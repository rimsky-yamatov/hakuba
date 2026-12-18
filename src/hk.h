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

/* ----------------------------------------------------------------- lexer */

typedef enum Tok {
  T_EOF, T_IDENT, T_INT, T_FLOAT, T_STRING, T_CHAR, T_SEMI,
  /* keywords */
  K_FN, K_VAR, K_LET, K_CONST, K_STRUCT, K_ENUM, K_TYPE, K_IF, K_ELSE, K_FOR,
  K_BREAK, K_CONTINUE, K_RETURN, K_EXTERN, K_IMPORT, K_DEFER, K_SWITCH,
  K_CASE, K_DEFAULT, K_AS, K_TRUE, K_FALSE, K_NIL, K_SIZEOF, K_ALIGNOF,
  /* punctuation */
  T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_LBRACK, T_RBRACK, T_COMMA,
  T_COLON, T_DOT, T_ELLIPSIS, T_ARROW, T_ASSIGN, T_DEFINE,
  /* operators */
  T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT, T_AMP, T_PIPE, T_CARET,
  T_TILDE, T_BANG, T_SHL, T_SHR, T_ANDAND, T_OROR, T_EQ, T_NE, T_LT, T_LE,
  T_GT, T_GE,
  T_PLUSW, T_MINUSW, T_STARW, /* wrapping:   +%  -%  *% */
  T_PLUSS, T_MINUSS, T_STARS, /* saturating: +|  -|  *| */
  T_ADD_ASSIGN, T_SUB_ASSIGN, T_MUL_ASSIGN, T_DIV_ASSIGN, T_REM_ASSIGN,
  T_AND_ASSIGN, T_OR_ASSIGN, T_XOR_ASSIGN, T_SHL_ASSIGN, T_SHR_ASSIGN,
  T_COUNT
} Tok;

typedef struct Token {
  Tok k;
  Loc loc;
  char *text;     /* identifier name / decoded string bytes */
  size_t len;     /* length of text (strings may contain NUL) */
  uint64_t ival;  /* integer and character literals */
  double fval;    /* float literals */
  bool autosemi;  /* T_SEMI inserted at a newline or end of file */
} Token;

const char *tok_name(Tok k);
/* Tokenise a whole source buffer; the result ends with T_EOF. */
Token *lex_all(const char *file, const char *src, int *ntok);

#endif /* HK_H */
