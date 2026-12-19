/* check.c - module loading, symbol tables, type resolution, constants */
#include "hk.h"
#include <libgen.h>

Options opts = {.checked = true, .bounds = true};

/* ------------------------------------------------------------------- map */

static unsigned hash_str(const char *s) {
  unsigned h = 2166136261u;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
  return h;
}

void *map_get(Map *m, const char *k) {
  if (!m->cap) return NULL;
  for (unsigned i = hash_str(k) & (unsigned)(m->cap - 1);; i = (i + 1) & (unsigned)(m->cap - 1)) {
    if (!m->e[i].k) return NULL;
    if (!strcmp(m->e[i].k, k)) return m->e[i].v;
  }
}

static void map_grow(Map *m) {
  MapEnt *old = m->e;
  int oldcap = m->cap;
  m->cap = oldcap ? oldcap * 2 : 16;
  m->e = xcalloc(sizeof(MapEnt) * (size_t)m->cap);
  m->n = 0;
  for (int i = 0; i < oldcap; i++)
    if (old[i].k) map_put(m, old[i].k, old[i].v);
  free(old);
}

void map_put(Map *m, const char *k, void *v) {
  if ((m->n + 1) * 10 > m->cap * 7) map_grow(m);
  for (unsigned i = hash_str(k) & (unsigned)(m->cap - 1);; i = (i + 1) & (unsigned)(m->cap - 1)) {
    if (!m->e[i].k) { m->e[i].k = k; m->e[i].v = v; m->n++; return; }
    if (!strcmp(m->e[i].k, k)) { m->e[i].v = v; return; }
  }
}

/* --------------------------------------------------------- module loading */

static Map loaded; /* key -> Mod */

static const char *std_lookup(const char *name) {
  if (opts.std_dir) {
    char *path = xasprintf("%s/%s.hkb", opts.std_dir, name);
    char *src = read_file(path, NULL);
    if (src) return src;
  }
  for (const StdSource *s = std_sources; s->name; s++)
    if (!strcmp(s->name, name)) return s->src;
  return NULL;
}

static const char *path_stem(const char *path) {
  const char *b = strrchr(path, '/');
  b = b ? b + 1 : path;
  const char *dot = strrchr(b, '.');
  return xstrndup(b, dot ? (size_t)(dot - b) : strlen(b));
}

static Mod *load_one(const char *key, const char *file, const char *src, bool root, ModVec *order);

static Mod *import_module(Mod *from, Decl *imp, ModVec *order) {
  const char *path = imp->path;
  if (!strncmp(path, "std/", 4)) {
    const char *name = path + 4;
    const char *key = xasprintf("std/%s", name);
    Mod *m = map_get(&loaded, key);
    if (m) return m;
    const char *src = std_lookup(name);
    if (!src) hk_error(imp->loc, "no standard library module '%s'", path);
    return load_one(key, xasprintf("<std>/%s.hkb", name), src, false, order);
  }
  char *dir = xstrdup(from->u->file);
  dir = dirname(dir);
  const char *rel = strstr(path, ".hkb") ? path : xasprintf("%s.hkb", path);
  char *file = xasprintf("%s/%s", dir, rel);
  char *rp = realpath(file, NULL);
  const char *key = rp ? rp : file;
  Mod *m = map_get(&loaded, key);
  if (m) {
    if (!m->u) hk_error(imp->loc, "import cycle through '%s'", path);
    return m;
  }
  char *src = read_file(file, NULL);
  if (!src) hk_error(imp->loc, "cannot read imported file '%s'", file);
  return load_one(key, file, src, false, order);
}

static Mod *load_one(const char *key, const char *file, const char *src, bool root, ModVec *order) {
  Mod *m = xcalloc(sizeof *m);
  m->key = key;
  m->root = root;
  m->name = path_stem(file);
  map_put(&loaded, key, m); /* registered before parsing imports: m->u == NULL marks "in progress" */
  Unit *u = parse_unit(file, src, m->name);
  for (int i = 0; i < u->decls.n; i++) {
    Decl *d = u->decls.p[i];
    if (d->k != D_IMPORT) continue;
    m->u = u; /* needed by import_module for relative paths */
    Mod *dep = import_module(m, d, order);
    m->u = NULL;
    Sym *s = xcalloc(sizeof *s);
    s->k = SYM_MODULE;
    s->mod = dep;
    s->name = d->alias ? d->alias : dep->name;
    s->decl = d;
    s->state = 2;
    if (map_get(&m->imports, s->name)) hk_error(d->loc, "module '%s' imported twice", s->name);
    map_put(&m->imports, s->name, s);
  }
  m->u = u;
  VEC_PUSH(*order, m);
  return m;
}

Mod *load_program(const char *file, ModVec *order) {
  char *src = read_file(file, NULL);
  if (!src) hk_error((Loc){0}, "cannot read '%s'", file);
  char *rp = realpath(file, NULL);
  return load_one(rp ? rp : file, file, src, true, order);
}

/* ---------------------------------------------------------- declarations */

static Map extern_syms; /* extern functions are shared across modules */

static Sym *new_sym(Mod *m, Decl *d, SymKind k) {
  Sym *s = xcalloc(sizeof *s);
  s->k = k;
  s->name = d->name;
  s->decl = d;
  s->mod = m;
  if (map_get(&m->syms, d->name)) hk_error(d->loc, "'%s' is already declared in this module", d->name);
  map_put(&m->syms, d->name, s);
  return s;
}

static const char *mangle(Mod *m, const char *name) {
  return m->root ? name : xasprintf("%s.%s", m->name, name);
}

void declare_module(Mod *m) {
  for (int i = 0; i < m->u->decls.n; i++) {
    Decl *d = m->u->decls.p[i];
    Sym *s;
    switch (d->k) {
      case D_IMPORT:
        break;
      case D_FN:
        if (d->recv) { /* methods live under "Type.name" in the module's namespace */
          TypeExpr *rt = d->recv->k == TE_PTR ? d->recv->elem : d->recv;
          if (rt->k != TE_NAME || rt->mod) hk_error(d->loc, "a method receiver must be T or *T for a type T of this module");
          Decl tmp = *d;
          tmp.name = xasprintf("%s.%s", rt->name, d->name);
          s = new_sym(m, &tmp, SYM_FN);
          s->decl = d;
          s->name = tmp.name;
          s->ir_name = mangle(m, tmp.name);
          break;
        }
        s = new_sym(m, d, SYM_FN);
        if (d->is_extern) {
          Sym *prev = map_get(&extern_syms, d->name);
          if (prev) {
            if (prev->decl->params.n != d->params.n) hk_error(d->loc, "extern '%s' is declared differently in module '%s'", d->name, prev->mod->name);
            s->idx = prev->idx;
            s->has_idx = true;
          } else {
            map_put(&extern_syms, d->name, s);
          }
          s->ir_name = d->name;
        } else {
          s->ir_name = mangle(m, d->name);
        }
        break;
      case D_STRUCT:
        s = new_sym(m, d, SYM_TYPE);
        s->ty = type_struct_new(d->name, d, m);
        s->state = 2;
        break;
      case D_ENUM: case D_TYPE:
        new_sym(m, d, SYM_TYPE);
        break;
      case D_CONST:
        new_sym(m, d, SYM_CONST);
        break;
      case D_VAR:
        s = new_sym(m, d, SYM_GLOBAL);
        s->ir_name = mangle(m, d->name);
        break;
    }
  }
}

Sym *lookup_sym(Mod *m, const char *name) { return map_get(&m->syms, name); }

/* The symbol a function declaration introduced (methods are keyed "Type.name"). */
Sym *decl_sym(Mod *m, Decl *d) {
  if (d->recv) {
    TypeExpr *rt = d->recv->k == TE_PTR ? d->recv->elem : d->recv;
    return map_get(&m->syms, xasprintf("%s.%s", rt->name, d->name));
  }
  return map_get(&m->syms, d->name);
}

/* Resolves `mod.name` / `name` to a symbol of module m, or NULL. */
static Sym *find_sym(Mod *m, const char *qual, const char *name) {
  if (qual) {
    Sym *ms = map_get(&m->imports, qual);
    if (!ms) return NULL;
    return map_get(&ms->mod->syms, name);
  }
  return map_get(&m->syms, name);
}

/* ---------------------------------------------------------------- types */

static Type *builtin_type(const char *n) {
  static const struct { const char *n; Type **t; } tbl[] = {
    {"void", &ty_void}, {"bool", &ty_bool}, {"i8", &ty_i8}, {"i16", &ty_i16},
    {"i32", &ty_i32}, {"i64", &ty_i64}, {"u8", &ty_u8}, {"u16", &ty_u16},
    {"u32", &ty_u32}, {"u64", &ty_u64}, {"f32", &ty_f32}, {"f64", &ty_f64},
    {"isize", &ty_i64}, {"usize", &ty_u64}, {"byte", &ty_u8},
  };
  for (size_t i = 0; i < sizeof tbl / sizeof *tbl; i++)
    if (!strcmp(tbl[i].n, n)) return *tbl[i].t;
  return NULL;
}

bool cv_fits(ConstVal v, Type *t) {
  if (t->k == TY_FLOAT) return true;
  if (t->k != TY_INT) return false;
  if (v.big) return !t->sign && t->bits == 64;
  if (t->bits == 64) return t->sign || v.i >= 0;
  int64_t lo = t->sign ? -((int64_t)1 << (t->bits - 1)) : 0;
  int64_t hi = t->sign ? ((int64_t)1 << (t->bits - 1)) - 1 : ((int64_t)1 << t->bits) - 1;
  return v.i >= lo && v.i <= hi;
}

Type *resolve_type(Mod *m, TypeExpr *te) {
  switch (te->k) {
    case TE_NAME: {
      if (!te->mod) {
        Type *b = builtin_type(te->name);
        if (b && !find_sym(m, NULL, te->name)) return b;
      }
      Sym *s = find_sym(m, te->mod, te->name);
      if (!s) {
        if (te->mod && !map_get(&m->imports, te->mod)) hk_error(te->loc, "unknown module '%s'", te->mod);
        hk_error(te->loc, "unknown type '%s%s%s'", te->mod ? te->mod : "", te->mod ? "." : "", te->name);
      }
      if (s->k != SYM_TYPE) hk_error(te->loc, "'%s' is not a type", te->name);
      return sym_type(s);
    }
    case TE_PTR:
      return type_ptr(resolve_type(m, te->elem));
    case TE_SLICE: {
      Type *e = resolve_type(m, te->elem);
      if (e == ty_void) hk_error(te->loc, "a slice of void is not allowed");
      return type_slice(e);
    }
    case TE_ARRAY: {
      Type *e = complete(resolve_type(m, te->elem));
      if (e == ty_void) hk_error(te->loc, "an array of void is not allowed");
      ConstVal c;
      if (!const_eval(m, te->len, &c) || c.k != CV_INT) hk_error(te->loc, "array length must be a constant integer");
      if (c.i < 0) hk_error(te->loc, "array length must not be negative");
      return type_array(e, c.i);
    }
    case TE_TUPLE: {
      Type **es = xmalloc(sizeof(Type *) * (size_t)te->params.n);
      for (int i = 0; i < te->params.n; i++) {
        es[i] = complete(resolve_type(m, te->params.p[i]));
        if (es[i] == ty_void) hk_error(te->loc, "a tuple element cannot be void");
      }
      return type_tuple(es, te->params.n);
    }
    case TE_FN: {
      Type **ps = xmalloc(sizeof(Type *) * (size_t)(te->params.n + 1));
      for (int i = 0; i < te->params.n; i++) ps[i] = resolve_type(m, te->params.p[i]);
      Type *r = te->ret ? resolve_type(m, te->ret) : ty_void;
      return type_fn(ps, te->params.n, r, te->variadic);
    }
  }
  return NULL;
}

Type *complete(Type *t) {
  if (t->k != TY_STRUCT || t->laid_out) return t;
  if (t->len == -2) hk_error(t->decl->loc, "struct '%s' contains itself", t->name);
  t->len = -2;
  Decl *d = t->decl;
  Type **fts = xmalloc(sizeof(Type *) * (size_t)(d->fields.n + 1));
  const char **fns = xmalloc(sizeof(char *) * (size_t)(d->fields.n + 1));
  for (int i = 0; i < d->fields.n; i++) {
    Field *f = &d->fields.p[i];
    for (int j = 0; j < i; j++)
      if (!strcmp(fns[j], f->name)) hk_error(f->loc, "duplicate field '%s' in struct '%s'", f->name, t->name);
    Type *ft = complete(resolve_type(t->mod, f->type));
    if (ft == ty_void) hk_error(f->loc, "field '%s' cannot be void", f->name);
    fts[i] = ft;
    fns[i] = f->name;
  }
  type_struct_layout(t, fts, fns, d->fields.n);
  t->len = 0;
  return t;
}

/* -------------------------------------------------------------- constants */

static ConstVal cv_int(int64_t i, Type *t) { return (ConstVal){.k = CV_INT, .i = i, .ty = t}; }
static ConstVal cv_flt(double f, Type *t) { return (ConstVal){.k = CV_FLOAT, .f = f, .ty = t}; }

/* Wraps an integer constant to the width of a typed integer type. */
static ConstVal cv_wrap(ConstVal v, Type *t) {
  if (t->k != TY_INT || t->bits == 64) return v;
  uint64_t mask = ((uint64_t)1 << t->bits) - 1;
  uint64_t u = (uint64_t)v.i & mask;
  if (t->sign && (u >> (t->bits - 1))) u |= ~mask;
  v.i = (int64_t)u;
  return v;
}

static bool is_lit(Type *t) { return t == ty_ilit || t == ty_flit; }

bool const_binary(Loc loc, Tok op, ConstVal a, ConstVal b, ConstVal *out) {
  if (a.k == CV_BOOL && b.k == CV_BOOL) {
    switch (op) {
      case T_ANDAND: *out = (ConstVal){.k = CV_BOOL, .i = a.i && b.i, .ty = ty_bool}; return true;
      case T_OROR: *out = (ConstVal){.k = CV_BOOL, .i = a.i || b.i, .ty = ty_bool}; return true;
      case T_EQ: *out = (ConstVal){.k = CV_BOOL, .i = a.i == b.i, .ty = ty_bool}; return true;
      case T_NE: *out = (ConstVal){.k = CV_BOOL, .i = a.i != b.i, .ty = ty_bool}; return true;
      default: return false;
    }
  }
  if (a.k == CV_BOOL || b.k == CV_BOOL || a.k == CV_STR || b.k == CV_STR) return false;
  Type *rt = !is_lit(a.ty) ? a.ty : !is_lit(b.ty) ? b.ty : (a.k == CV_FLOAT || b.k == CV_FLOAT) ? ty_flit : ty_ilit;
  if (!is_lit(a.ty) && !is_lit(b.ty) && a.ty != b.ty) hk_error(loc, "mismatched types %s and %s in constant expression", type_str(a.ty), type_str(b.ty));
  if (a.k == CV_FLOAT || b.k == CV_FLOAT || rt->k == TY_FLOAT || rt->k == TY_FLIT) {
    double x = a.k == CV_FLOAT ? a.f : (double)a.i, y = b.k == CV_FLOAT ? b.f : (double)b.i;
    switch (op) {
      case T_PLUS: *out = cv_flt(x + y, rt); return true;
      case T_MINUS: *out = cv_flt(x - y, rt); return true;
      case T_STAR: *out = cv_flt(x * y, rt); return true;
      case T_SLASH: *out = cv_flt(x / y, rt); return true;
      case T_EQ: *out = (ConstVal){.k = CV_BOOL, .i = x == y, .ty = ty_bool}; return true;
      case T_NE: *out = (ConstVal){.k = CV_BOOL, .i = x != y, .ty = ty_bool}; return true;
      case T_LT: *out = (ConstVal){.k = CV_BOOL, .i = x < y, .ty = ty_bool}; return true;
      case T_LE: *out = (ConstVal){.k = CV_BOOL, .i = x <= y, .ty = ty_bool}; return true;
      case T_GT: *out = (ConstVal){.k = CV_BOOL, .i = x > y, .ty = ty_bool}; return true;
      case T_GE: *out = (ConstVal){.k = CV_BOOL, .i = x >= y, .ty = ty_bool}; return true;
      default: return false;
    }
  }
  int64_t x = a.i, y = b.i, r;
  bool uns = rt->k == TY_INT && !rt->sign;
  switch (op) {
    case T_PLUS: case T_PLUSW: r = (int64_t)((uint64_t)x + (uint64_t)y); break;
    case T_MINUS: case T_MINUSW: r = (int64_t)((uint64_t)x - (uint64_t)y); break;
    case T_STAR: case T_STARW: r = (int64_t)((uint64_t)x * (uint64_t)y); break;
    case T_SLASH: case T_PERCENT:
      if (!y) hk_error(loc, "division by zero in constant expression");
      if (uns) r = op == T_SLASH ? (int64_t)((uint64_t)x / (uint64_t)y) : (int64_t)((uint64_t)x % (uint64_t)y);
      else r = op == T_SLASH ? (y == -1 ? (int64_t)(0 - (uint64_t)x) : x / y) : (y == -1 ? 0 : x % y);
      break;
    case T_AMP: r = x & y; break;
    case T_PIPE: r = x | y; break;
    case T_CARET: r = x ^ y; break;
    case T_SHL:
      if (y < 0 || y > 63) hk_error(loc, "shift count out of range in constant expression");
      r = (int64_t)((uint64_t)x << y);
      break;
    case T_SHR:
      if (y < 0 || y > 63) hk_error(loc, "shift count out of range in constant expression");
      r = uns ? (int64_t)((uint64_t)x >> y) : x >> y;
      break;
    case T_EQ: *out = (ConstVal){.k = CV_BOOL, .i = x == y, .ty = ty_bool}; return true;
    case T_NE: *out = (ConstVal){.k = CV_BOOL, .i = x != y, .ty = ty_bool}; return true;
    case T_LT: *out = (ConstVal){.k = CV_BOOL, .i = uns ? (uint64_t)x < (uint64_t)y : x < y, .ty = ty_bool}; return true;
    case T_LE: *out = (ConstVal){.k = CV_BOOL, .i = uns ? (uint64_t)x <= (uint64_t)y : x <= y, .ty = ty_bool}; return true;
    case T_GT: *out = (ConstVal){.k = CV_BOOL, .i = uns ? (uint64_t)x > (uint64_t)y : x > y, .ty = ty_bool}; return true;
    case T_GE: *out = (ConstVal){.k = CV_BOOL, .i = uns ? (uint64_t)x >= (uint64_t)y : x >= y, .ty = ty_bool}; return true;
    default: return false;
  }
  ConstVal v = cv_int(r, rt);
  if (rt->k == TY_INT) {
    if (op == T_PLUS || op == T_MINUS || op == T_STAR) {
      ConstVal w = cv_wrap(v, rt);
      if (w.i != v.i || !cv_fits(v, rt)) hk_error(loc, "constant expression overflows %s", type_str(rt));
    }
    v = cv_wrap(v, rt);
  }
  *out = v;
  return true;
}

bool const_unary(Loc loc, Tok op, ConstVal x, ConstVal *out) {
  if (op == T_MINUS) {
    if (x.k == CV_FLOAT) { *out = cv_flt(-x.f, x.ty); return true; }
    if (x.k != CV_INT) return false;
    ConstVal v = cv_int((int64_t)(0 - (uint64_t)x.i), x.ty);
    if (x.ty->k == TY_INT && !cv_fits(v, x.ty)) hk_error(loc, "constant expression overflows %s", type_str(x.ty));
    *out = cv_wrap(v, x.ty);
    return true;
  }
  if (op == T_BANG && x.k == CV_BOOL) { *out = (ConstVal){.k = CV_BOOL, .i = !x.i, .ty = ty_bool}; return true; }
  if (op == T_TILDE && x.k == CV_INT) { *out = cv_wrap(cv_int(~x.i, x.ty), x.ty); return true; }
  return false;
}

bool const_cast(ConstVal x, Type *t, ConstVal *out) {
  if (t->k == TY_INT && x.k == CV_INT) { *out = cv_wrap(cv_int(x.i, t), t); return true; }
  if (t->k == TY_INT && x.k == CV_FLOAT) { /* like the runtime conversion: truncate, saturate, NaN -> 0 */
    double f = x.f;
    int64_t v;
    if (f != f) v = 0;
    else if (t->sign) {
      double hi = t->bits == 64 ? 9223372036854775807.0 : (double)(((int64_t)1 << (t->bits - 1)) - 1);
      double lo = t->bits == 64 ? -9223372036854775808.0 : -(double)((int64_t)1 << (t->bits - 1));
      v = f >= hi ? (t->bits == 64 ? INT64_MAX : (int64_t)hi) : f <= lo ? (t->bits == 64 ? INT64_MIN : (int64_t)lo) : (int64_t)f;
    } else {
      double hi = t->bits == 64 ? 18446744073709551615.0 : (double)(((int64_t)1 << t->bits) - 1);
      if (f <= 0) v = 0;
      else if (f >= hi) v = t->bits == 64 ? (int64_t)UINT64_MAX : (int64_t)hi;
      else v = (int64_t)(uint64_t)f;
    }
    *out = cv_int(v, t);
    return true;
  }
  if (t->k == TY_INT && x.k == CV_BOOL) { *out = cv_int(x.i, t); return true; }
  if (t->k == TY_FLOAT && x.k == CV_INT) { *out = cv_flt((double)x.i, t); return true; }
  if (t->k == TY_FLOAT && x.k == CV_FLOAT) { *out = cv_flt(t->bits == 32 ? (double)(float)x.f : x.f, t); return true; }
  return false;
}

static Sym *const_target(Mod *m, Expr *e, Sym **enum_owner) {
  *enum_owner = NULL;
  if (e->k == E_IDENT) {
    Sym *s = map_get(&m->syms, e->name);
    return s && s->k == SYM_CONST ? s : NULL;
  }
  if (e->k == E_FIELD && e->x->k == E_IDENT) {
    Sym *base = map_get(&m->syms, e->x->name);
    if (base && base->k == SYM_TYPE) {
      sym_type(base);
      Sym *mem = map_get(&base->members, e->name);
      *enum_owner = base;
      return mem;
    }
    Sym *ms = map_get(&m->imports, e->x->name);
    if (ms) {
      Sym *s = map_get(&ms->mod->syms, e->name);
      return s && s->k == SYM_CONST ? s : NULL;
    }
  }
  return NULL;
}

bool const_eval(Mod *m, Expr *e, ConstVal *out) {
  switch (e->k) {
    case E_INT:
      *out = cv_int((int64_t)e->ival, ty_ilit);
      out->big = e->ival > (uint64_t)INT64_MAX;
      return true;
    case E_CHAR:
      *out = cv_int((int64_t)e->ival, ty_ilit);
      return true;
    case E_FLOAT:
      *out = cv_flt(e->fval, ty_flit);
      return true;
    case E_STR:
      *out = (ConstVal){.k = CV_STR, .i = (int64_t)e->slen, .str = e->str, .ty = type_slice(ty_u8)};
      return true;
    case E_BOOL:
      *out = (ConstVal){.k = CV_BOOL, .i = (int64_t)e->ival, .ty = ty_bool};
      return true;
    case E_IDENT: case E_FIELD: {
      Sym *owner;
      Sym *s = const_target(m, e, &owner);
      if (!s) return false;
      sym_type(s);
      *out = s->cv;
      return true;
    }
    case E_SIZEOF: case E_ALIGNOF: {
      Type *t = complete(resolve_type(m, e->type));
      *out = cv_int(e->k == E_SIZEOF ? t->size : t->align, ty_ilit);
      return true;
    }
    case E_UNARY: {
      ConstVal x;
      if (e->op == T_STAR || e->op == T_AMP || !const_eval(m, e->x, &x)) return false;
      return const_unary(e->loc, e->op, x, out);
    }
    case E_BINARY: {
      ConstVal a, b;
      if (!const_eval(m, e->x, &a) || !const_eval(m, e->y, &b)) return false;
      return const_binary(e->loc, e->op, a, b, out);
    }
    case E_CAST: {
      ConstVal x;
      if (!const_eval(m, e->x, &x)) return false;
      return const_cast(x, resolve_type(m, e->type), out);
    }
    default:
      return false;
  }
}

/* ------------------------------------------------------ symbol resolution */

static Type *enum_base(Sym *s) {
  Decl *d = s->decl;
  if (!d->ret) return ty_i32;
  Type *b = resolve_type(s->mod, d->ret);
  if (b->k != TY_INT || b->is_enum) hk_error(d->loc, "enum '%s' needs an integer base type", d->name);
  return b;
}

static void resolve_enum(Sym *s) {
  Decl *d = s->decl;
  Type *base = enum_base(s);
  s->ty = type_enum_new(d->name, base);
  s->ty->mod = s->mod;
  int64_t next = 0;
  for (int i = 0; i < d->members.n; i++) {
    Member *mb = &d->members.p[i];
    if (map_get(&s->members, mb->name)) hk_error(mb->loc, "duplicate enum member '%s'", mb->name);
    if (mb->value) {
      ConstVal c;
      if (!const_eval(s->mod, mb->value, &c) || c.k != CV_INT) hk_error(mb->loc, "enum value must be a constant integer");
      next = c.i;
    }
    ConstVal v = cv_int(next, s->ty);
    if (!cv_fits(v, base)) hk_error(mb->loc, "enum value %lld does not fit in %s", (long long)next, type_str(base));
    Sym *ms = xcalloc(sizeof *ms);
    ms->k = SYM_CONST;
    ms->name = mb->name;
    ms->mod = s->mod;
    ms->ty = s->ty;
    ms->cv = v;
    ms->state = 2;
    map_put(&s->members, mb->name, ms);
    next++;
  }
}

static Type *fn_sig_type(Sym *s) {
  Decl *d = s->decl;
  Type **ps = xmalloc(sizeof(Type *) * (size_t)(d->params.n + 1));
  for (int i = 0; i < d->params.n; i++) {
    ps[i] = complete(resolve_type(s->mod, d->params.p[i].type));
    if (ps[i] == ty_void) hk_error(d->params.p[i].loc, "parameter '%s' cannot be void", d->params.p[i].name);
  }
  Type *r = d->ret ? complete(resolve_type(s->mod, d->ret)) : ty_void;
  return type_fn(ps, d->params.n, r, d->variadic);
}

static Type *lit_default(Type *t) { return t == ty_ilit ? ty_i64 : t == ty_flit ? ty_f64 : t; }

Type *sym_type(Sym *s) {
  if (s->state == 2) return s->ty;
  if (s->state == 1) hk_error(s->decl->loc, "'%s' is defined in terms of itself", s->name);
  s->state = 1;
  Decl *d = s->decl;
  switch (s->k) {
    case SYM_TYPE:
      if (d->k == D_ENUM) resolve_enum(s);
      else if (d->k == D_TYPE) s->ty = resolve_type(s->mod, d->ret);
      break;
    case SYM_FN:
      s->ty = fn_sig_type(s);
      break;
    case SYM_CONST: {
      ConstVal c;
      if (!const_eval(s->mod, d->value, &c)) hk_error(d->loc, "initialiser of const '%s' is not a constant expression", d->name);
      if (d->ret) {
        Type *t = resolve_type(s->mod, d->ret);
        if (c.k == CV_STR ? t != type_slice(ty_u8) : c.k == CV_BOOL ? t != ty_bool : (t->k != TY_INT && t->k != TY_FLOAT)) hk_error(d->loc, "cannot initialise const '%s' of type %s with this value", d->name, type_str(t));
        if (c.k == CV_FLOAT && t->k == TY_INT) hk_error(d->loc, "cannot initialise integer const '%s' with a float", d->name);
        if (c.k == CV_INT && t->k == TY_INT && !is_lit(c.ty) && c.ty != t) hk_error(d->loc, "cannot initialise const of type %s with a %s", type_str(t), type_str(c.ty));
        if (c.k == CV_INT && t->k == TY_INT && !cv_fits(c, t)) hk_error(d->loc, "constant %lld overflows %s", (long long)c.i, type_str(t));
        if (c.k == CV_STR) { /* already a []u8 */ }
        else if (c.k == CV_INT && t->k == TY_FLOAT) c = cv_flt((double)c.i, t);
        else if (c.k == CV_FLOAT) c = cv_flt(t->bits == 32 ? (double)(float)c.f : c.f, t);
        else c.ty = t;
      }
      s->cv = c;
      s->ty = c.ty;
      break;
    }
    case SYM_GLOBAL:
      if (d->ret) s->ty = complete(resolve_type(s->mod, d->ret));
      else {
        ConstVal c;
        if (!d->value || !const_eval(s->mod, d->value, &c)) hk_error(d->loc, "cannot infer the type of '%s'; add a type", d->name);
        s->ty = lit_default(c.ty);
      }
      break;
    case SYM_MODULE:
      break;
  }
  s->state = 2;
  return s->ty;
}
