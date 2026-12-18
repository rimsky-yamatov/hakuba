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

static bool cv_fits(ConstVal v, Type *t) {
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
