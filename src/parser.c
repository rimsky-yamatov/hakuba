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
    case T_LPAREN:
      next(p);
      te->k = TE_TUPLE;
      do { VEC_PUSH(te->params, parse_type(p)); } while (accept(p, T_COMMA));
      if (te->params.n < 2) hk_error(t->loc, "a tuple type needs at least two elements");
      expect(p, T_RPAREN);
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
      if (cur(p)->k == T_COMMA) { /* (a, b, ...) */
        Expr *tup = new_expr(E_TUPLE, t->loc);
        VEC_PUSH(tup->args, e);
        while (accept(p, T_COMMA)) VEC_PUSH(tup->args, parse_expr(p));
        e = tup;
      }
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
      if (cur(p)->k == T_INT) e->name = xasprintf("_%llu", (unsigned long long)next(p)->ival); /* t.0 */
      else e->name = expect(p, T_IDENT)->text;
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

/* ------------------------------------------------------------ statements */

static void end_stmt(Parser *p) {
  Token *t = cur(p);
  if (t->k == T_SEMI) { next(p); return; }
  if (t->k == T_RBRACE || t->k == T_EOF) return;
  hk_error(t->loc, "unexpected %s after statement", describe(t));
}

static bool is_assign_op(Tok k) {
  switch (k) {
    case T_ASSIGN: case T_ADD_ASSIGN: case T_SUB_ASSIGN: case T_MUL_ASSIGN:
    case T_DIV_ASSIGN: case T_REM_ASSIGN: case T_AND_ASSIGN: case T_OR_ASSIGN:
    case T_XOR_ASSIGN: case T_SHL_ASSIGN: case T_SHR_ASSIGN:
    case T_PLUSW_ASSIGN: case T_MINUSW_ASSIGN: case T_STARW_ASSIGN:
    case T_PLUSS_ASSIGN: case T_MINUSS_ASSIGN: case T_STARS_ASSIGN:
      return true;
    default:
      return false;
  }
}

/* Expression statement, assignment, or short variable declaration. */
static Stmt *parse_simple(Parser *p) {
  Loc loc = cur(p)->loc;
  Expr *e = parse_expr(p);
  Token *t = cur(p);
  if (t->k == T_COMMA) { /* a, b := f()   or   a, b = b, a */
    Stmt *s = new_stmt(S_DESTRUCT, loc);
    VEC_PUSH(s->lhs, e);
    while (accept(p, T_COMMA)) VEC_PUSH(s->lhs, parse_expr(p));
    Token *op = cur(p);
    if (op->k != T_DEFINE && op->k != T_ASSIGN) hk_error(op->loc, "expected ':=' or '=' after the list of names, found %s", describe(op));
    next(p);
    s->op = op->k;
    s->e = parse_expr(p);
    if (cur(p)->k == T_COMMA) { /* a, b = x, y */
      Expr *tup = new_expr(E_TUPLE, s->e->loc);
      VEC_PUSH(tup->args, s->e);
      while (accept(p, T_COMMA)) VEC_PUSH(tup->args, parse_expr(p));
      s->e = tup;
    }
    return s;
  }
  if (t->k == T_DEFINE) {
    if (e->k != E_IDENT) hk_error(e->loc, "the left side of ':=' must be a name");
    next(p);
    Stmt *s = new_stmt(S_VAR, loc);
    s->name = e->name;
    s->e = parse_expr(p);
    return s;
  }
  if (is_assign_op(t->k)) {
    next(p);
    Stmt *s = new_stmt(S_ASSIGN, t->loc);
    s->op = t->k;
    s->e = e;
    s->rhs = parse_expr(p);
    return s;
  }
  Stmt *s = new_stmt(S_EXPR, loc);
  s->e = e;
  return s;
}

static Stmt *parse_var_stmt(Parser *p, bool is_const) {
  Token *kw = next(p);
  Stmt *s = new_stmt(is_const ? S_CONST : S_VAR, kw->loc);
  s->is_let = kw->k == K_LET;
  s->name = expect(p, T_IDENT)->text;
  if (accept(p, T_COLON)) s->type = parse_type(p);
  if (accept(p, T_ASSIGN)) s->e = parse_expr(p);
  else if (is_const || s->is_let) hk_error(kw->loc, "'%s %s' needs an initial value", kw->k == K_CONST ? "const" : "let", s->name);
  else if (!s->type) hk_error(kw->loc, "'var %s' needs a type or an initial value", s->name);
  return s;
}

static Stmt *parse_if(Parser *p) {
  Token *kw = next(p);
  Stmt *s = new_stmt(S_IF, kw->loc);
  bool save = p->nostruct;
  p->nostruct = true;
  Stmt *first = parse_simple(p);
  if (cur(p)->k == T_SEMI && !cur(p)->autosemi) { /* if init; cond { */
    next(p);
    s->init = first;
    s->e = parse_expr(p);
  } else {
    if (first->k != S_EXPR) hk_error(first->loc, "expected a condition");
    s->e = first->e;
  }
  p->nostruct = save;
  s->then = parse_block(p);
  if (cur(p)->k == T_SEMI && cur(p)->autosemi && peek_k(p, 1) == K_ELSE) next(p);
  if (accept(p, K_ELSE)) {
    if (cur(p)->k == K_IF) s->els = parse_if(p);
    else s->els = parse_block(p);
  }
  return s;
}

/* for i in a..b { }   for i in a..=b { }   for x in xs { }   for i, x in xs { } */
static Stmt *parse_range_for(Parser *p, Token *kw) {
  Stmt *s = new_stmt(S_RANGE, kw->loc);
  s->name = expect(p, T_IDENT)->text;
  if (accept(p, T_COMMA)) s->name2 = expect(p, T_IDENT)->text;
  expect(p, K_IN);
  bool save = p->nostruct;
  p->nostruct = true;
  s->e = parse_expr(p);
  if (cur(p)->k == T_DOTDOT || cur(p)->k == T_DOTDOTEQ) {
    if (s->name2) hk_error(kw->loc, "a numeric range binds one variable");
    s->op = next(p)->k;
    s->rhs = parse_expr(p);
  }
  p->nostruct = save;
  s->then = parse_block(p);
  return s;
}

static Stmt *parse_for(Parser *p) {
  Token *kw = next(p);
  if (cur(p)->k == T_IDENT && (peek_k(p, 1) == K_IN || (peek_k(p, 1) == T_COMMA && peek_k(p, 3) == K_IN)))
    return parse_range_for(p, kw);
  Stmt *s = new_stmt(S_FOR, kw->loc);
  bool save = p->nostruct;
  p->nostruct = true;
  if (cur(p)->k != T_LBRACE) {
    Stmt *first = NULL;
    if (cur(p)->k != T_SEMI) first = parse_simple(p);
    if (cur(p)->k == T_SEMI) { /* three-clause form */
      next(p);
      s->init = first;
      if (cur(p)->k != T_SEMI) s->e = parse_expr(p);
      expect(p, T_SEMI);
      if (cur(p)->k != T_LBRACE) s->post = parse_simple(p);
    } else {
      if (!first || first->k != S_EXPR) hk_error(kw->loc, "expected a loop condition");
      s->e = first->e;
    }
  }
  p->nostruct = save;
  s->then = parse_block(p);
  return s;
}

static Stmt *parse_switch(Parser *p) {
  Token *kw = next(p);
  Stmt *s = new_stmt(S_SWITCH, kw->loc);
  bool save = p->nostruct;
  p->nostruct = true;
  if (cur(p)->k != T_LBRACE) s->e = parse_expr(p);
  p->nostruct = save;
  expect(p, T_LBRACE);
  skip_autosemi(p);
  while (cur(p)->k != T_RBRACE) {
    SwitchCase c = {0};
    c.loc = cur(p)->loc;
    if (accept(p, K_DEFAULT)) c.is_default = true;
    else {
      expect(p, K_CASE);
      do { VEC_PUSH(c.values, parse_expr(p)); } while (accept(p, T_COMMA));
    }
    expect(p, T_COLON);
    for (;;) {
      while (cur(p)->k == T_SEMI) next(p);
      Tok k = cur(p)->k;
      if (k == K_CASE || k == K_DEFAULT || k == T_RBRACE || k == T_EOF) break;
      extern Stmt *parse_stmt_ext(Parser *);
      VEC_PUSH(c.body, parse_stmt_ext(p));
    }
    VEC_PUSH(s->cases, c);
  }
  expect(p, T_RBRACE);
  return s;
}

static Stmt *parse_stmt(Parser *p) {
  Token *t = cur(p);
  Stmt *s;
  if (t->k == T_IDENT && peek_k(p, 1) == T_COLON && (peek_k(p, 2) == K_FOR || peek_k(p, 2) == K_SWITCH)) {
    next(p);
    next(p);
    s = parse_stmt(p); /* outer: for ... { } */
    s->label = t->text;
    return s;
  }
  switch (t->k) {
    case T_LBRACE:
      return parse_block(p);
    case K_VAR: case K_LET: case K_CONST:
      s = parse_var_stmt(p, t->k == K_CONST);
      end_stmt(p);
      return s;
    case K_IF:
      return parse_if(p);
    case K_FOR:
      return parse_for(p);
    case K_SWITCH:
      return parse_switch(p);
    case K_BREAK: case K_CONTINUE:
      next(p);
      s = new_stmt(t->k == K_BREAK ? S_BREAK : S_CONTINUE, t->loc);
      if (cur(p)->k == T_IDENT) s->label = next(p)->text; /* break outer */
      end_stmt(p);
      return s;
    case K_RETURN:
      next(p);
      s = new_stmt(S_RETURN, t->loc);
      if (cur(p)->k != T_SEMI && cur(p)->k != T_RBRACE) {
        s->e = parse_expr(p);
        if (cur(p)->k == T_COMMA) { /* return a, b */
          Expr *tup = new_expr(E_TUPLE, s->e->loc);
          VEC_PUSH(tup->args, s->e);
          while (accept(p, T_COMMA)) VEC_PUSH(tup->args, parse_expr(p));
          s->e = tup;
        }
      }
      end_stmt(p);
      return s;
    case K_DEFER:
      next(p);
      s = new_stmt(S_DEFER, t->loc);
      s->e = parse_expr(p);
      if (s->e->k != E_CALL) hk_error(t->loc, "'defer' needs a function call");
      end_stmt(p);
      return s;
    default:
      s = parse_simple(p);
      end_stmt(p);
      return s;
  }
}

Stmt *parse_stmt_ext(Parser *p) { return parse_stmt(p); }

static Stmt *parse_block(Parser *p) {
  Token *open = expect(p, T_LBRACE);
  Stmt *b = new_stmt(S_BLOCK, open->loc);
  for (;;) {
    while (cur(p)->k == T_SEMI) next(p);
    if (cur(p)->k == T_RBRACE) break;
    if (cur(p)->k == T_EOF) hk_error(open->loc, "unclosed '{'");
    VEC_PUSH(b->stmts, parse_stmt(p));
  }
  expect(p, T_RBRACE);
  return b;
}

/* ---------------------------------------------------------- declarations */

static void parse_params(Parser *p, Decl *d) {
  expect(p, T_LPAREN);
  int first = d->params.n;
  skip_autosemi(p);
  while (cur(p)->k != T_RPAREN) {
    if (accept(p, T_ELLIPSIS)) { d->variadic = true; break; }
    Token *n = expect(p, T_IDENT);
    Param pr = {n->text, NULL, n->loc};
    VEC_PUSH(d->params, pr);
    if (accept(p, T_COLON)) {
      TypeExpr *te = parse_type(p);
      for (int i = first; i < d->params.n; i++) d->params.p[i].type = te;
      first = d->params.n;
    } else if (cur(p)->k != T_COMMA) {
      expect(p, T_COLON);
    }
    skip_autosemi(p);
    if (!accept(p, T_COMMA)) break;
    skip_autosemi(p);
  }
  if (first != d->params.n) hk_error(d->params.p[first].loc, "parameter '%s' has no type", d->params.p[first].name);
  expect(p, T_RPAREN);
}

static Decl *new_decl(DeclKind k, Loc loc) {
  Decl *d = xcalloc(sizeof *d);
  d->k = k;
  d->loc = loc;
  return d;
}

static Decl *parse_fn(Parser *p, bool is_extern) {
  Token *kw = expect(p, K_FN);
  Decl *d = new_decl(D_FN, kw->loc);
  d->is_extern = is_extern;
  if (cur(p)->k == T_LPAREN) { /* method: fn (self: *T) name(...) */
    if (is_extern) hk_error(cur(p)->loc, "an extern function cannot be a method");
    next(p);
    Token *rn = expect(p, T_IDENT);
    expect(p, T_COLON);
    Param rp = {rn->text, parse_type(p), rn->loc};
    VEC_PUSH(d->params, rp);
    d->recv = rp.type;
    expect(p, T_RPAREN);
  }
  d->name = expect(p, T_IDENT)->text;
  parse_params(p, d);
  if (accept(p, T_ARROW)) d->ret = parse_type(p);
  if (is_extern) {
    if (cur(p)->k == T_LBRACE) hk_error(cur(p)->loc, "an extern function has no body");
    end_stmt(p);
  } else {
    if (d->variadic) hk_error(kw->loc, "only extern functions can be variadic");
    d->body = parse_block(p);
  }
  return d;
}

static Decl *parse_struct(Parser *p) {
  Token *kw = next(p);
  Decl *d = new_decl(D_STRUCT, kw->loc);
  d->name = expect(p, T_IDENT)->text;
  expect(p, T_LBRACE);
  for (;;) {
    while (cur(p)->k == T_SEMI || cur(p)->k == T_COMMA) next(p);
    if (cur(p)->k == T_RBRACE) break;
    int first = d->fields.n;
    for (;;) {
      Token *n = expect(p, T_IDENT);
      Field f = {n->text, NULL, n->loc};
      VEC_PUSH(d->fields, f);
      if (!accept(p, T_COMMA)) break;
    }
    expect(p, T_COLON);
    TypeExpr *te = parse_type(p);
    for (int i = first; i < d->fields.n; i++) d->fields.p[i].type = te;
    end_stmt(p);
  }
  expect(p, T_RBRACE);
  return d;
}

static Decl *parse_enum(Parser *p) {
  Token *kw = next(p);
  Decl *d = new_decl(D_ENUM, kw->loc);
  d->name = expect(p, T_IDENT)->text;
  if (accept(p, T_COLON)) d->ret = parse_type(p);
  expect(p, T_LBRACE);
  for (;;) {
    while (cur(p)->k == T_SEMI || cur(p)->k == T_COMMA) next(p);
    if (cur(p)->k == T_RBRACE) break;
    Token *n = expect(p, T_IDENT);
    Member m = {n->text, NULL, n->loc};
    if (accept(p, T_ASSIGN)) m.value = parse_expr(p);
    VEC_PUSH(d->members, m);
  }
  expect(p, T_RBRACE);
  return d;
}

static Decl *parse_global(Parser *p, bool is_const) {
  Token *kw = next(p);
  Decl *d = new_decl(is_const ? D_CONST : D_VAR, kw->loc);
  d->name = expect(p, T_IDENT)->text;
  if (accept(p, T_COLON)) d->ret = parse_type(p);
  if (accept(p, T_ASSIGN)) d->value = parse_expr(p);
  else if (is_const) hk_error(kw->loc, "'const %s' needs a value", d->name);
  else if (!d->ret) hk_error(kw->loc, "'var %s' needs a type or an initial value", d->name);
  end_stmt(p);
  return d;
}

static Decl *parse_decl(Parser *p) {
  Token *t = cur(p);
  Decl *d;
  switch (t->k) {
    case K_FN:
      return parse_fn(p, false);
    case K_EXTERN:
      next(p);
      if (cur(p)->k == T_STRING) next(p); /* extern "c" fn ... : the ABI string is accepted and ignored */
      return parse_fn(p, true);
    case K_STRUCT:
      return parse_struct(p);
    case K_ENUM:
      return parse_enum(p);
    case K_CONST:
      return parse_global(p, true);
    case K_VAR:
      return parse_global(p, false);
    case K_TYPE:
      next(p);
      d = new_decl(D_TYPE, t->loc);
      d->name = expect(p, T_IDENT)->text;
      expect(p, T_ASSIGN);
      d->ret = parse_type(p);
      end_stmt(p);
      return d;
    case K_IMPORT:
      next(p);
      d = new_decl(D_IMPORT, t->loc);
      d->path = expect(p, T_STRING)->text;
      if (accept(p, K_AS)) d->alias = expect(p, T_IDENT)->text;
      end_stmt(p);
      return d;
    default:
      hk_error(t->loc, "expected a declaration, found %s", describe(t));
  }
}

Unit *parse_unit(const char *file, const char *src, const char *name) {
  Parser p = {0};
  p.t = lex_all(file, src, &p.n);
  p.file = file;
  Unit *u = xcalloc(sizeof *u);
  u->file = file;
  u->name = name;
  for (;;) {
    while (cur(&p)->k == T_SEMI) next(&p);
    if (cur(&p)->k == T_EOF) break;
    VEC_PUSH(u->decls, parse_decl(&p));
  }
  return u;
}
