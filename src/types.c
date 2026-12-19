/* types.c - semantic types, interning and layout */
#include "hk.h"

Type *ty_void, *ty_bool, *ty_i8, *ty_i16, *ty_i32, *ty_i64, *ty_u8, *ty_u16,
    *ty_u32, *ty_u64, *ty_f32, *ty_f64, *ty_ilit, *ty_flit, *ty_nil;

static Type *mk(TyKind k, int64_t size) {
  Type *t = xcalloc(sizeof *t);
  t->k = k;
  t->size = t->align = size;
  return t;
}

static Type *mk_int(int bits, bool sign) {
  Type *t = mk(TY_INT, bits / 8);
  t->bits = bits;
  t->sign = sign;
  return t;
}

static Type *mk_float(int bits) {
  Type *t = mk(TY_FLOAT, bits / 8);
  t->bits = bits;
  return t;
}

void types_init(void) {
  ty_void = mk(TY_VOID, 0);
  ty_bool = mk(TY_BOOL, 1);
  ty_i8 = mk_int(8, true);   ty_i16 = mk_int(16, true);
  ty_i32 = mk_int(32, true); ty_i64 = mk_int(64, true);
  ty_u8 = mk_int(8, false);  ty_u16 = mk_int(16, false);
  ty_u32 = mk_int(32, false); ty_u64 = mk_int(64, false);
  ty_f32 = mk_float(32);     ty_f64 = mk_float(64);
  ty_ilit = mk(TY_ILIT, 8);
  ty_flit = mk(TY_FLIT, 8);
  ty_nil = mk(TY_NIL, 8);
}

Type *type_ptr(Type *elem) {
  if (!elem->ptr_to) {
    Type *t = mk(TY_PTR, 8);
    t->elem = elem;
    elem->ptr_to = t;
  }
  return elem->ptr_to;
}

Type *type_slice(Type *elem) {
  if (!elem->slice_of) {
    Type *t = mk(TY_SLICE, 16);
    t->align = 8;
    t->elem = elem;
    elem->slice_of = t;
  }
  return elem->slice_of;
}

/* Arrays and function types are interned in a flat list (programs are small). */
static Type **interned;
static int ninterned, capinterned;

static Type *intern(Type *t) {
  if (ninterned == capinterned) {
    capinterned = capinterned ? capinterned * 2 : 32;
    interned = xrealloc(interned, sizeof(Type *) * (size_t)capinterned);
  }
  interned[ninterned++] = t;
  return t;
}

Type *type_array(Type *elem, int64_t len) {
  for (int i = 0; i < ninterned; i++)
    if (interned[i]->k == TY_ARRAY && interned[i]->elem == elem && interned[i]->len == len) return interned[i];
  Type *t = mk(TY_ARRAY, 0);
  t->elem = elem;
  t->len = len;
  t->align = elem->align ? elem->align : 1;
  t->size = elem->size * len;
  return intern(t);
}

Type *type_fn(Type **params, int n, Type *ret, bool variadic) {
  for (int i = 0; i < ninterned; i++) {
    Type *t = interned[i];
    if (t->k != TY_FN || t->nparams != n || t->ret != ret || t->variadic != variadic) continue;
    bool same = true;
    for (int j = 0; j < n && same; j++) same = t->params[j] == params[j];
    if (same) return t;
  }
  Type *t = mk(TY_FN, 8);
  t->params = xmalloc(sizeof(Type *) * (size_t)(n ? n : 1));
  memcpy(t->params, params, sizeof(Type *) * (size_t)n);
  t->nparams = n;
  t->ret = ret;
  t->variadic = variadic;
  return intern(t);
}

Type *type_struct_new(const char *name, Decl *d, struct Mod *m) {
  Type *t = mk(TY_STRUCT, 0);
  t->name = name;
  t->decl = d;
  t->mod = m;
  return t;
}

/* A tuple is an anonymous struct with fields _0, _1, ... (interned). */
Type *type_tuple(Type **elems, int n) {
  for (int i = 0; i < ninterned; i++) {
    Type *t = interned[i];
    if (t->k != TY_STRUCT || t->decl || t->nfields != n || !t->laid_out || !t->name || t->name[0] != '(') continue;
    bool same = true;
    for (int j = 0; j < n && same; j++) same = t->fields[j].ty == elems[j];
    if (same) return t;
  }
  Type *t = mk(TY_STRUCT, 0);
  const char **names = xmalloc(sizeof(char *) * (size_t)n);
  char *nm = xstrdup("(");
  for (int i = 0; i < n; i++) {
    names[i] = xasprintf("_%d", i);
    nm = xasprintf("%s%s%s", nm, i ? ", " : "", type_str(elems[i]));
  }
  t->name = xasprintf("%s)", nm);
  type_struct_layout(t, elems, names, n);
  return intern(t);
}

Type *type_enum_new(const char *name, Type *base) {
  Type *t = mk_int(base->bits, base->sign);
  t->is_enum = true;
  t->name = name;
  return t;
}

/* C-compatible layout: natural alignment, trailing padding. */
void type_struct_layout(Type *t, Type **ftypes, const char **fnames, int n) {
  t->fields = xcalloc(sizeof(SField) * (size_t)(n ? n : 1));
  t->nfields = n;
  int64_t off = 0, align = 1;
  for (int i = 0; i < n; i++) {
    Type *ft = ftypes[i];
    int64_t a = ft->align ? ft->align : 1;
    off = (off + a - 1) / a * a;
    t->fields[i] = (SField){fnames[i], ft, off};
    off += ft->size;
    if (a > align) align = a;
  }
  t->align = align;
  t->size = (off + align - 1) / align * align;
  t->laid_out = true;
}

SField *struct_field(Type *t, const char *name) {
  for (int i = 0; i < t->nfields; i++)
    if (!strcmp(t->fields[i].name, name)) return &t->fields[i];
  return NULL;
}

bool type_is_int(Type *t) { return t->k == TY_INT || t->k == TY_ILIT; }
bool type_is_float(Type *t) { return t->k == TY_FLOAT || t->k == TY_FLIT; }
bool type_is_aggregate(Type *t) { return t->k == TY_STRUCT || t->k == TY_ARRAY || t->k == TY_SLICE; }
bool type_is_scalar(Type *t) { return !type_is_aggregate(t) && t->k != TY_VOID; }

rch_type type_ir(Type *t) {
  switch (t->k) {
    case TY_BOOL: return RCH_I8;
    case TY_INT:
      return t->bits == 8 ? RCH_I8 : t->bits == 16 ? RCH_I16 : t->bits == 32 ? RCH_I32 : RCH_I64;
    case TY_FLOAT: return t->bits == 32 ? RCH_F32 : RCH_F64;
    case TY_PTR: case TY_FN: case TY_NIL: return RCH_PTR;
    case TY_ILIT: return RCH_I64;
    case TY_FLIT: return RCH_F64;
    case TY_VOID: return RCH_VOID;
    default: return RCH_PTR; /* aggregates are passed around by address */
  }
}

const char *type_str(Type *t) {
  switch (t->k) {
    case TY_VOID: return "void";
    case TY_BOOL: return "bool";
    case TY_INT:
      if (t->is_enum) return t->name;
      return xasprintf("%c%d", t->sign ? 'i' : 'u', t->bits);
    case TY_FLOAT: return xasprintf("f%d", t->bits);
    case TY_PTR: return xasprintf("*%s", type_str(t->elem));
    case TY_SLICE: return xasprintf("[]%s", type_str(t->elem));
    case TY_ARRAY: return xasprintf("[%lld]%s", (long long)t->len, type_str(t->elem));
    case TY_STRUCT: return t->name;
    case TY_ILIT: return "untyped integer";
    case TY_FLIT: return "untyped float";
    case TY_NIL: return "nil";
    case TY_FN: {
      char *s = xstrdup("fn(");
      for (int i = 0; i < t->nparams; i++) s = xasprintf("%s%s%s", s, i ? ", " : "", type_str(t->params[i]));
      if (t->variadic) s = xasprintf("%s%s...", s, t->nparams ? ", " : "");
      s = xasprintf("%s)", s);
      if (t->ret != ty_void) s = xasprintf("%s -> %s", s, type_str(t->ret));
      return s;
    }
  }
  return "?";
}
