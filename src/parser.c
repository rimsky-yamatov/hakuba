/* parser.c - recursive descent parser producing the AST in hk.h */
#include "hk.h"

typedef struct Parser {
  Token *t;
  int pos, n;
  const char *file;
  bool nostruct; /* composite literals are not allowed (control clause headers) */
} Parser;

static Token *cur(Parser *p) { return &p->t[p->pos]; }

static Tok peek_k(Parser *p, int off) {
  int i = p->pos + off;
  return i < p->n ? p->t[i].k : T_EOF;
}

static Token *next(Parser *p) {
  Token *t = cur(p);
  if (t->k != T_EOF) p->pos++;
  return t;
}

static bool accept(Parser *p, Tok k) {
  if (cur(p)->k != k) return false;
  next(p);
  return true;
}

static const char *describe(Token *t) {
  switch (t->k) {
    case T_IDENT: return xasprintf("identifier '%s'", t->text);
    case T_SEMI: return t->autosemi ? "end of line" : "';'";
    default: return tok_name(t->k);
  }
}

static Token *expect(Parser *p, Tok k) {
  Token *t = cur(p);
  if (t->k != k) hk_error(t->loc, "expected %s, found %s", tok_name(k), describe(t));
  return next(p);
}

static void skip_autosemi(Parser *p) {
  while (cur(p)->k == T_SEMI && cur(p)->autosemi) next(p);
}

static Expr *new_expr(ExprKind k, Loc loc) {
  Expr *e = xcalloc(sizeof *e);
  e->k = k;
  e->loc = loc;
  return e;
}

static Stmt *new_stmt(StmtKind k, Loc loc) {
  Stmt *s = xcalloc(sizeof *s);
  s->k = k;
  s->loc = loc;
  return s;
}

static Expr *parse_expr(Parser *p);
static Stmt *parse_block(Parser *p);

/* ----------------------------------------------------------------- types */

static TypeExpr *parse_type(Parser *p) {
  Token *t = cur(p);
  TypeExpr *te = xcalloc(sizeof *te);
  te->loc = t->loc;
  switch (t->k) {
    case T_STAR:
      next(p);
      te->k = TE_PTR;
      te->elem = parse_type(p);
      return te;
    case T_LBRACK:
      next(p);
      if (accept(p, T_RBRACK)) {
        te->k = TE_SLICE;
      } else {
        te->k = TE_ARRAY;
        bool save = p->nostruct;
        p->nostruct = false;
        te->len = parse_expr(p);
        p->nostruct = save;
        expect(p, T_RBRACK);
      }
      te->elem = parse_type(p);
      return te;
    case K_FN:
      next(p);
      te->k = TE_FN;
      expect(p, T_LPAREN);
      while (cur(p)->k != T_RPAREN) {
        if (accept(p, T_ELLIPSIS)) { te->variadic = true; break; }
        VEC_PUSH(te->params, parse_type(p));
        if (!accept(p, T_COMMA)) break;
      }
      expect(p, T_RPAREN);
      if (accept(p, T_ARROW)) te->ret = parse_type(p);
      return te;
    case T_IDENT:
      next(p);
      te->k = TE_NAME;
      te->name = t->text;
      if (accept(p, T_DOT)) {
        te->mod = te->name;
        te->name = expect(p, T_IDENT)->text;
      }
      return te;
    default:
      hk_error(t->loc, "expected a type, found %s", describe(t));
  }
}
