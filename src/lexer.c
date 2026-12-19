/* lexer.c - turns Hakuba source into tokens */
#include "hk.h"

typedef struct Lex {
  const char *file, *src, *p;
  int line, col;
  Token *toks;
  int n, cap;
} Lex;

static const struct { const char *s; Tok k; } keywords[] = {
  {"fn", K_FN}, {"var", K_VAR}, {"let", K_LET}, {"const", K_CONST},
  {"struct", K_STRUCT}, {"enum", K_ENUM}, {"type", K_TYPE}, {"if", K_IF},
  {"else", K_ELSE}, {"for", K_FOR}, {"break", K_BREAK},
  {"continue", K_CONTINUE}, {"return", K_RETURN}, {"extern", K_EXTERN},
  {"import", K_IMPORT}, {"defer", K_DEFER}, {"switch", K_SWITCH},
  {"case", K_CASE}, {"default", K_DEFAULT}, {"as", K_AS}, {"true", K_TRUE},
  {"false", K_FALSE}, {"nil", K_NIL}, {"sizeof", K_SIZEOF},
  {"alignof", K_ALIGNOF}, {"in", K_IN},
};

static const char *tok_names[T_COUNT] = {
  [T_EOF] = "end of file", [T_IDENT] = "identifier", [T_INT] = "integer",
  [T_FLOAT] = "float", [T_STRING] = "string", [T_CHAR] = "character",
  [T_SEMI] = "';'", [K_FN] = "'fn'", [K_VAR] = "'var'", [K_LET] = "'let'",
  [K_CONST] = "'const'", [K_STRUCT] = "'struct'", [K_ENUM] = "'enum'",
  [K_TYPE] = "'type'", [K_IF] = "'if'", [K_ELSE] = "'else'", [K_FOR] = "'for'",
  [K_BREAK] = "'break'", [K_CONTINUE] = "'continue'", [K_RETURN] = "'return'",
  [K_EXTERN] = "'extern'", [K_IMPORT] = "'import'", [K_DEFER] = "'defer'",
  [K_SWITCH] = "'switch'", [K_CASE] = "'case'", [K_DEFAULT] = "'default'",
  [K_AS] = "'as'", [K_TRUE] = "'true'", [K_FALSE] = "'false'", [K_NIL] = "'nil'",
  [K_SIZEOF] = "'sizeof'", [K_ALIGNOF] = "'alignof'", [K_IN] = "'in'",
  [T_DOTDOT] = "'..'", [T_DOTDOTEQ] = "'..='",
  [T_LPAREN] = "'('", [T_RPAREN] = "')'", [T_LBRACE] = "'{'", [T_RBRACE] = "'}'",
  [T_LBRACK] = "'['", [T_RBRACK] = "']'", [T_COMMA] = "','", [T_COLON] = "':'",
  [T_DOT] = "'.'", [T_ELLIPSIS] = "'...'", [T_ARROW] = "'->'", [T_ASSIGN] = "'='",
  [T_DEFINE] = "':='", [T_PLUS] = "'+'", [T_MINUS] = "'-'", [T_STAR] = "'*'",
  [T_SLASH] = "'/'", [T_PERCENT] = "'%'", [T_AMP] = "'&'", [T_PIPE] = "'|'",
  [T_CARET] = "'^'", [T_TILDE] = "'~'", [T_BANG] = "'!'", [T_SHL] = "'<<'",
  [T_SHR] = "'>>'", [T_ANDAND] = "'&&'", [T_OROR] = "'||'", [T_EQ] = "'=='",
  [T_NE] = "'!='", [T_LT] = "'<'", [T_LE] = "'<='", [T_GT] = "'>'", [T_GE] = "'>='",
  [T_PLUSW] = "'+%'", [T_MINUSW] = "'-%'", [T_STARW] = "'*%'",
  [T_PLUSS] = "'+|'", [T_MINUSS] = "'-|'", [T_STARS] = "'*|'",
  [T_ADD_ASSIGN] = "'+='", [T_SUB_ASSIGN] = "'-='", [T_MUL_ASSIGN] = "'*='",
  [T_DIV_ASSIGN] = "'/='", [T_REM_ASSIGN] = "'%='", [T_AND_ASSIGN] = "'&='",
  [T_OR_ASSIGN] = "'|='", [T_XOR_ASSIGN] = "'^='", [T_SHL_ASSIGN] = "'<<='",
  [T_SHR_ASSIGN] = "'>>='",
  [T_PLUSW_ASSIGN] = "'+%='", [T_MINUSW_ASSIGN] = "'-%='", [T_STARW_ASSIGN] = "'*%='",
  [T_PLUSS_ASSIGN] = "'+|='", [T_MINUSS_ASSIGN] = "'-|='", [T_STARS_ASSIGN] = "'*|='",
};

const char *tok_name(Tok k) { return tok_names[k] ? tok_names[k] : "?"; }

static Loc here(Lex *l) { return (Loc){l->file, l->line, l->col}; }

static int peekc(Lex *l, int off) { return (unsigned char)l->p[off]; }

static int adv(Lex *l) {
  int c = (unsigned char)*l->p;
  if (!c) return 0;
  l->p++;
  if (c == '\n') { l->line++; l->col = 1; }
  else l->col++;
  return c;
}

static Token *emit(Lex *l, Tok k, Loc loc) {
  if (l->n == l->cap) {
    l->cap = l->cap ? l->cap * 2 : 256;
    l->toks = xrealloc(l->toks, sizeof(Token) * (size_t)l->cap);
  }
  Token *t = &l->toks[l->n++];
  memset(t, 0, sizeof *t);
  t->k = k;
  t->loc = loc;
  return t;
}

static bool is_ident_start(int c) { return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80; }
static bool is_digit(int c) { return c >= '0' && c <= '9'; }
static bool is_ident_char(int c) { return is_ident_start(c) || is_digit(c); }

static void lex_ident(Lex *l) {
  Loc loc = here(l);
  const char *s = l->p;
  while (is_ident_char(peekc(l, 0))) adv(l);
  size_t n = (size_t)(l->p - s);
  for (size_t i = 0; i < sizeof keywords / sizeof *keywords; i++)
    if (strlen(keywords[i].s) == n && !memcmp(keywords[i].s, s, n)) {
      emit(l, keywords[i].k, loc);
      return;
    }
  Token *t = emit(l, T_IDENT, loc);
  t->text = xstrndup(s, n);
  t->len = n;
}

static int digit_val(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return 99;
}

static void lex_number(Lex *l) {
  Loc loc = here(l);
  int base = 10;
  if (peekc(l, 0) == '0') {
    int c = peekc(l, 1);
    if (c == 'x' || c == 'X') base = 16;
    else if (c == 'b' || c == 'B') base = 2;
    else if (c == 'o' || c == 'O') base = 8;
    if (base != 10) { adv(l); adv(l); }
  }
  uint64_t v = 0;
  int ndig = 0;
  for (;;) {
    int c = peekc(l, 0);
    if (c == '_') { adv(l); continue; }
    int d = digit_val(c);
    if (d >= base) break;
    if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) hk_error(loc, "integer literal overflows 64 bits");
    v = v * (uint64_t)base + (uint64_t)d;
    ndig++;
    adv(l);
  }
  if (!ndig) hk_error(loc, "missing digits in number literal");
  /* fraction and exponent make it a float literal (decimal only) */
  if (base == 10 && ((peekc(l, 0) == '.' && is_digit(peekc(l, 1))) || peekc(l, 0) == 'e' || peekc(l, 0) == 'E')) {
    const char *start = l->p;
    (void)start;
    char buf[128];
    int bn = snprintf(buf, sizeof buf, "%llu", (unsigned long long)v);
    if (peekc(l, 0) == '.') {
      buf[bn++] = (char)adv(l);
      while (is_digit(peekc(l, 0)) || peekc(l, 0) == '_') {
        int c = adv(l);
        if (c != '_' && bn < 100) buf[bn++] = (char)c;
      }
    }
    if (peekc(l, 0) == 'e' || peekc(l, 0) == 'E') {
      buf[bn++] = (char)adv(l);
      if (peekc(l, 0) == '+' || peekc(l, 0) == '-') buf[bn++] = (char)adv(l);
      if (!is_digit(peekc(l, 0))) hk_error(loc, "missing exponent digits in float literal");
      while (is_digit(peekc(l, 0)) && bn < 120) buf[bn++] = (char)adv(l);
    }
    buf[bn] = 0;
    Token *t = emit(l, T_FLOAT, loc);
    t->fval = strtod(buf, NULL);
    return;
  }
  Token *t = emit(l, T_INT, loc);
  t->ival = v;
}

/* Decodes one escape sequence after a backslash; returns the byte value. */
static int lex_escape(Lex *l) {
  Loc loc = here(l);
  int c = adv(l);
  switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case '0': return 0;
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case 'a': return 7;
    case 'b': return 8;
    case 'f': return 12;
    case 'v': return 11;
    case 'e': return 27;
    case 'x': {
      int h = digit_val(peekc(l, 0)), g = digit_val(peekc(l, 1));
      if (h > 15 || g > 15) hk_error(loc, "invalid \\x escape");
      adv(l); adv(l);
      return h * 16 + g;
    }
    default: hk_error(loc, "unknown escape sequence '\\%c'", c ? c : '?');
  }
}

static void lex_string(Lex *l) {
  Loc loc = here(l);
  adv(l); /* opening quote */
  size_t cap = 32, n = 0;
  char *buf = xmalloc(cap);
  for (;;) {
    int c = peekc(l, 0);
    if (!c || c == '\n') hk_error(loc, "unterminated string literal");
    adv(l);
    if (c == '"') break;
    if (c == '\\') c = lex_escape(l);
    if (n + 1 >= cap) { cap *= 2; buf = xrealloc(buf, cap); }
    buf[n++] = (char)c;
  }
  buf[n] = 0;
  Token *t = emit(l, T_STRING, loc);
  t->text = buf;
  t->len = n;
}

/* A character literal is a Unicode code point (UTF-8 in the source). */
static void lex_char(Lex *l) {
  Loc loc = here(l);
  adv(l);
  int c = peekc(l, 0);
  uint32_t v;
  if (!c || c == '\n' || c == '\'') hk_error(loc, "empty or unterminated character literal");
  adv(l);
  if (c == '\\') v = (uint32_t)lex_escape(l);
  else if (c < 0x80) v = (uint32_t)c;
  else {
    int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
    v = (uint32_t)c & (extra == 3 ? 0x07u : extra == 2 ? 0x0fu : 0x1fu);
    while (extra--) {
      int d = peekc(l, 0);
      if ((d & 0xc0) != 0x80) hk_error(loc, "invalid UTF-8 in character literal");
      v = (v << 6) | ((uint32_t)d & 0x3fu);
      adv(l);
    }
  }
  if (peekc(l, 0) != '\'') hk_error(loc, "character literal must hold one character");
  adv(l);
  Token *t = emit(l, T_CHAR, loc);
  t->ival = v;
}

/* Skips blanks and comments. Returns true if a newline was crossed. */
static bool lex_skip_space(Lex *l) {
  bool nl = false;
  for (;;) {
    int c = peekc(l, 0);
    if (c == ' ' || c == '\t' || c == '\r') adv(l);
    else if (c == '\n') { nl = true; adv(l); }
    else if (c == '/' && peekc(l, 1) == '/') {
      while (peekc(l, 0) && peekc(l, 0) != '\n') adv(l);
    } else if (c == '/' && peekc(l, 1) == '*') {
      Loc loc = here(l);
      adv(l); adv(l);
      for (;;) {
        if (!peekc(l, 0)) hk_error(loc, "unterminated block comment");
        if (peekc(l, 0) == '*' && peekc(l, 1) == '/') { adv(l); adv(l); break; }
        if (peekc(l, 0) == '\n') nl = true;
        adv(l);
      }
    } else break;
  }
  return nl;
}

/* Operators and punctuation, longest match first. */
static const struct { const char *s; Tok k; } puncts[] = {
  {"<<=", T_SHL_ASSIGN}, {">>=", T_SHR_ASSIGN}, {"...", T_ELLIPSIS},
  {"+%=", T_PLUSW_ASSIGN}, {"-%=", T_MINUSW_ASSIGN}, {"*%=", T_STARW_ASSIGN},
  {"+|=", T_PLUSS_ASSIGN}, {"-|=", T_MINUSS_ASSIGN}, {"*|=", T_STARS_ASSIGN},
  {"..=", T_DOTDOTEQ}, {"..", T_DOTDOT},
  {"->", T_ARROW}, {":=", T_DEFINE}, {"<<", T_SHL}, {">>", T_SHR},
  {"&&", T_ANDAND}, {"||", T_OROR}, {"==", T_EQ}, {"!=", T_NE}, {"<=", T_LE},
  {">=", T_GE}, {"+%", T_PLUSW}, {"-%", T_MINUSW}, {"*%", T_STARW},
  {"+|", T_PLUSS}, {"-|", T_MINUSS}, {"*|", T_STARS}, {"+=", T_ADD_ASSIGN},
  {"-=", T_SUB_ASSIGN}, {"*=", T_MUL_ASSIGN}, {"/=", T_DIV_ASSIGN},
  {"%=", T_REM_ASSIGN}, {"&=", T_AND_ASSIGN}, {"|=", T_OR_ASSIGN},
  {"^=", T_XOR_ASSIGN}, {"(", T_LPAREN}, {")", T_RPAREN}, {"{", T_LBRACE},
  {"}", T_RBRACE}, {"[", T_LBRACK}, {"]", T_RBRACK}, {",", T_COMMA},
  {":", T_COLON}, {".", T_DOT}, {"=", T_ASSIGN}, {"+", T_PLUS}, {"-", T_MINUS},
  {"*", T_STAR}, {"/", T_SLASH}, {"%", T_PERCENT}, {"&", T_AMP}, {"|", T_PIPE},
  {"^", T_CARET}, {"~", T_TILDE}, {"!", T_BANG}, {"<", T_LT}, {">", T_GT},
  {";", T_SEMI},
};

static bool lex_punct(Lex *l) {
  for (size_t i = 0; i < sizeof puncts / sizeof *puncts; i++) {
    size_t n = strlen(puncts[i].s);
    if (!strncmp(l->p, puncts[i].s, n)) {
      Loc loc = here(l);
      for (size_t k = 0; k < n; k++) adv(l);
      emit(l, puncts[i].k, loc);
      return true;
    }
  }
  return false;
}

/* Go-style semicolon insertion: a newline ends a statement after a token
 * that can end one. */
static bool ends_statement(Tok k) {
  switch (k) {
    case T_IDENT: case T_INT: case T_FLOAT: case T_STRING: case T_CHAR:
    case T_RPAREN: case T_RBRACK: case T_RBRACE: case K_RETURN: case K_BREAK:
    case K_CONTINUE: case K_TRUE: case K_FALSE: case K_NIL:
      return true;
    default:
      return false;
  }
}

static void auto_semi(Lex *l, Loc loc) {
  if (l->n && ends_statement(l->toks[l->n - 1].k)) emit(l, T_SEMI, loc)->autosemi = true;
}

Token *lex_all(const char *file, const char *src, int *ntok) {
  Lex L = {file, src, src, 1, 1, NULL, 0, 0};
  Lex *l = &L;
  for (;;) {
    Loc before = here(l);
    if (lex_skip_space(l)) auto_semi(l, before);
    int c = peekc(l, 0);
    if (!c) break;
    if (is_ident_start(c)) { lex_ident(l); continue; }
    if (is_digit(c)) { lex_number(l); continue; }
    if (c == '"') { lex_string(l); continue; }
    if (c == '\'') { lex_char(l); continue; }
    if (lex_punct(l)) continue;
    hk_error(here(l), "unexpected character '%c'", c);
  }
  auto_semi(l, here(l));
  emit(l, T_EOF, here(l));
  *ntok = l->n;
  return l->toks;
}
