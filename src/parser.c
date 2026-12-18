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

/* ----------------------------------------------------------- expressions */

static int binprec(Tok k) {
  switch (k) {
    case T_OROR: return 1;
    case T_ANDAND: return 2;
    case T_EQ: case T_NE: case T_LT: case T_LE: case T_GT: case T_GE: return 3;
    case T_PLUS: case T_MINUS: case T_PIPE: case T_CARET:
    case T_PLUSW: case T_MINUSW: case T_PLUSS: case T_MINUSS: return 4;
    case T_STAR: case T_SLASH: case T_PERCENT: case T_SHL: case T_SHR:
    case T_AMP: case T_STARW: case T_STARS: return 5;
    default: return 0;
  }
}

/* Reinterprets `x` (an identifier or module.Name selector) as a type name. */
static TypeExpr *expr_as_type(Expr *x) {
  TypeExpr *te = xcalloc(sizeof *te);
  te->k = TE_NAME;
  te->loc = x->loc;
  if (x->k == E_IDENT) te->name = x->name;
  else {
    te->mod = x->x->name;
    te->name = x->name;
  }
  return te;
}

static bool is_type_name_expr(Expr *x) {
  return x->k == E_IDENT || (x->k == E_FIELD && x->x->k == E_IDENT);
}

/* Is the `{` at the cursor the start of a composite literal? */
static bool at_struct_lit(Parser *p, Expr *x) {
  if (p->nostruct || cur(p)->k != T_LBRACE || !is_type_name_expr(x)) return false;
  Tok a = peek_k(p, 1);
  return a == T_RBRACE || (a == T_IDENT && peek_k(p, 2) == T_COLON);
}

static Expr *parse_struct_lit(Parser *p, Expr *tn) {
  Expr *e = new_expr(E_STRUCTLIT, tn->loc);
  e->type = expr_as_type(tn);
  expect(p, T_LBRACE);
  bool save = p->nostruct;
  p->nostruct = false;
  skip_autosemi(p);
  while (cur(p)->k != T_RBRACE) {
    Token *f = expect(p, T_IDENT);
    expect(p, T_COLON);
    FieldInit fi = {f->text, parse_expr(p), f->loc};
    VEC_PUSH(e->fields, fi);
    skip_autosemi(p);
    if (!accept(p, T_COMMA)) break;
    skip_autosemi(p);
  }
  skip_autosemi(p);
  p->nostruct = save;
  expect(p, T_RBRACE);
  return e;
}

static void parse_call_args(Parser *p, Expr *call) {
  bool save = p->nostruct;
  p->nostruct = false;
  skip_autosemi(p);
  while (cur(p)->k != T_RPAREN) {
    VEC_PUSH(call->args, parse_expr(p));
    skip_autosemi(p);
    if (!accept(p, T_COMMA)) break;
    skip_autosemi(p);
  }
  p->nostruct = save;
  expect(p, T_RPAREN);
}

static Expr *parse_array_lit(Parser *p) {
  Loc loc = cur(p)->loc;
  Expr *e = new_expr(E_ARRAYLIT, loc);
  e->type = parse_type(p);
  if (e->type->k != TE_ARRAY && e->type->k != TE_SLICE) hk_error(loc, "expected an array or slice type before '{'");
  expect(p, T_LBRACE);
  bool save = p->nostruct;
  p->nostruct = false;
  skip_autosemi(p);
  while (cur(p)->k != T_RBRACE) {
    VEC_PUSH(e->args, parse_expr(p));
    skip_autosemi(p);
    if (!accept(p, T_COMMA)) break;
    skip_autosemi(p);
  }
  p->nostruct = save;
  expect(p, T_RBRACE);
  return e;
}

static Expr *parse_primary(Parser *p) {
  Token *t = cur(p);
  Expr *e;
  switch (t->k) {
    case T_INT:
      next(p);
      e = new_expr(E_INT, t->loc);
      e->ival = t->ival;
      return e;
    case T_FLOAT:
      next(p);
      e = new_expr(E_FLOAT, t->loc);
      e->fval = t->fval;
      return e;
    case T_CHAR:
      next(p);
      e = new_expr(E_CHAR, t->loc);
      e->ival = t->ival;
      return e;
    case T_STRING:
      next(p);
      e = new_expr(E_STR, t->loc);
      e->str = t->text;
      e->slen = t->len;
      return e;
    case K_TRUE: case K_FALSE:
      next(p);
      e = new_expr(E_BOOL, t->loc);
      e->ival = t->k == K_TRUE;
      return e;
    case K_NIL:
      next(p);
      return new_expr(E_NIL, t->loc);
    case T_IDENT:
      next(p);
      e = new_expr(E_IDENT, t->loc);
      e->name = t->text;
      return e;
    case T_LPAREN: {
      next(p);
      bool save = p->nostruct;
      p->nostruct = false;
      e = parse_expr(p);
      p->nostruct = save;
      expect(p, T_RPAREN);
      return e;
    }
    case K_SIZEOF: case K_ALIGNOF:
      next(p);
      e = new_expr(t->k == K_SIZEOF ? E_SIZEOF : E_ALIGNOF, t->loc);
      expect(p, T_LPAREN);
      e->type = parse_type(p);
      expect(p, T_RPAREN);
      return e;
    case T_LBRACK:
      return parse_array_lit(p);
    default:
      hk_error(t->loc, "expected an expression, found %s", describe(t));
  }
}

static Expr *parse_postfix(Parser *p) {
  Expr *x = parse_primary(p);
  for (;;) {
    Token *t = cur(p);
    if (t->k == T_LPAREN) {
      next(p);
      Expr *c = new_expr(E_CALL, t->loc);
      c->x = x;
      parse_call_args(p, c);
      x = c;
    } else if (t->k == T_LBRACK) {
      next(p);
      bool save = p->nostruct;
      p->nostruct = false;
      Expr *lo = NULL, *hi = NULL;
      bool is_slice = false;
      if (cur(p)->k != T_COLON) lo = parse_expr(p);
      if (accept(p, T_COLON)) {
        is_slice = true;
        if (cur(p)->k != T_RBRACK) hi = parse_expr(p);
      }
      p->nostruct = save;
      expect(p, T_RBRACK);
      Expr *e = new_expr(is_slice ? E_SLICE : E_INDEX, t->loc);
      e->x = x;
      e->y = lo;
      e->z = hi;
      x = e;
    } else if (t->k == T_DOT) {
      next(p);
      Expr *e = new_expr(E_FIELD, t->loc);
      e->x = x;
      e->name = expect(p, T_IDENT)->text;
      x = e;
    } else if (t->k == T_LBRACE && at_struct_lit(p, x)) {
      x = parse_struct_lit(p, x);
    } else {
      return x;
    }
  }
}

static Expr *parse_unary(Parser *p) {
  Token *t = cur(p);
  switch (t->k) {
    case T_MINUS: case T_BANG: case T_TILDE: case T_STAR: case T_AMP: {
      next(p);
      Expr *e = new_expr(E_UNARY, t->loc);
      e->op = t->k;
      e->x = parse_unary(p);
      return e;
    }
    default:
      return parse_postfix(p);
  }
}

static Expr *parse_binary(Parser *p, int minprec) {
  Expr *x = parse_unary(p);
  for (;;) {
    Token *t = cur(p);
    if (t->k == K_AS) { /* binds tighter than every binary operator */
      next(p);
      Expr *c = new_expr(E_CAST, t->loc);
      c->x = x;
      c->type = parse_type(p);
      x = c;
      continue;
    }
    int prec = binprec(t->k);
    if (!prec || prec < minprec) return x;
    next(p);
    Expr *e = new_expr(E_BINARY, t->loc);
    e->op = t->k;
    e->x = x;
    e->y = parse_binary(p, prec + 1);
    x = e;
  }
}

static Expr *parse_expr(Parser *p) { return parse_binary(p, 1); }
