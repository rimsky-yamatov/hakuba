/* gen.c - type checking and lowering to Raicho IR (through the builder API) */
#include "hk.h"

/* Trap codes used by the generated checks. */
#define TRAP_OVERFLOW 0x48010001u
#define TRAP_BOUNDS 0x48010002u
#define TRAP_SHIFT 0x48010003u
#define TRAP_UNREACHABLE 0x48010004u
#define TRAP_PANIC 0x48010005u

static rch_module *M;
static Mod *CM; /* module whose code is being generated */

/* ------------------------------------------------------------ blocks, fn */

typedef struct Blk {
  rch_block *b;
  int refs; /* number of branches that target it */
} Blk;

typedef struct Local {
  const char *name;
  Type *ty;
  uint32_t slot;
  rch_val ptr;   /* by_ptr: aggregate parameter living in the caller's memory */
  bool by_ptr;
  bool is_let;
  bool is_const;
  ConstVal cv;
} Local;

typedef struct Loop {
  Blk *brk, *cont; /* cont == NULL for a switch */
  int defer_mark;
} Loop;

typedef struct Scope { int nlocals, ndefers; } Scope;

static struct Fn {
  rch_func *f;
  Blk *cur;
  rch_builder *bld;
  bool term;     /* current block already has a terminator */
  Loc loc;
  Type *ret;
  Sym *sym;
  bool has_sret, main_void;
  rch_val sret;
  Local *locals;
  int nlocals, caplocals;
  Scope scopes[128];
  int nscopes;
  Expr **defers;
  int ndefers, capdefers;
  Loop loops[64];
  int nloops;
} F;

static Blk *blk_new(size_t nargs, const rch_type *types) {
  Blk *b = xcalloc(sizeof *b);
  b->b = rch_v1_block_new(F.f, nargs, types);
  return b;
}

static void blk_start(Blk *b) {
  F.cur = b;
  F.bld = rch_v1_builder_at(b->b);
  F.term = false;
  if (F.loc.file) rch_v1_builder_set_loc(F.bld, F.loc.file, (uint32_t)F.loc.line, (uint32_t)F.loc.col);
}

/* Code after a terminator lands in a fresh, unreachable block. */
static rch_builder *B(void) {
  if (F.term) blk_start(blk_new(0, NULL));
  return F.bld;
}

static void set_loc(Loc l) {
  F.loc = l;
  if (!F.term && F.bld) rch_v1_builder_set_loc(F.bld, l.file, (uint32_t)l.line, (uint32_t)l.col);
}

static void br(Blk *to, const rch_val *args, size_t n) {
  rch_builder *b = B();
  to->refs++;
  rch_v1_br(b, to->b, args, n);
  F.term = true;
}

static void brif(rch_val c, Blk *t, Blk *f) {
  rch_builder *b = B();
  t->refs++;
  f->refs++;
  rch_v1_brif(b, c, t->b, NULL, 0, f->b, NULL, 0);
  F.term = true;
}

static rch_val iconst(rch_type t, int64_t v) { return rch_v1_iconst(B(), t, v); }

/* if (cond) trap(code); */
static void trap_if(rch_val cond, uint32_t code) {
  Blk *t = blk_new(0, NULL), *ok = blk_new(0, NULL);
  brif(cond, t, ok);
  blk_start(t);
  rch_v1_trap(F.bld, code);
  F.term = true;
  blk_start(ok);
}

/* ------------------------------------------------------------- locals */

static void scope_push(void) {
  if (F.nscopes == 128) hk_error(F.loc, "blocks are nested too deeply");
  F.scopes[F.nscopes++] = (Scope){F.nlocals, F.ndefers};
}

static void emit_defers(int from);

static void scope_pop(void) {
  Scope s = F.scopes[--F.nscopes];
  if (!F.term) emit_defers(s.ndefers);
  F.nlocals = s.nlocals;
  F.ndefers = s.ndefers;
}

static Local *find_local(const char *name) {
  for (int i = F.nlocals - 1; i >= 0; i--)
    if (!strcmp(F.locals[i].name, name)) return &F.locals[i];
  return NULL;
}

static Local *add_local(Loc loc, const char *name, Type *ty) {
  for (int i = F.nlocals - 1; i >= F.scopes[F.nscopes - 1].nlocals; i--)
    if (!strcmp(F.locals[i].name, name)) hk_error(loc, "'%s' is already declared in this block", name);
  if (F.nlocals == F.caplocals) {
    F.caplocals = F.caplocals ? F.caplocals * 2 : 16;
    F.locals = xrealloc(F.locals, sizeof(Local) * (size_t)F.caplocals);
  }
  Local *l = &F.locals[F.nlocals++];
  memset(l, 0, sizeof *l);
  l->name = name;
  l->ty = ty;
  return l;
}

static uint32_t new_slot(Type *t) {
  return rch_v1_func_slot_new(F.f, (uint64_t)(t->size ? t->size : 1), (uint32_t)(t->align ? t->align : 1));
}

static rch_val temp_addr(Type *t) { return rch_v1_slotaddr(B(), new_slot(t)); }

/* ------------------------------------------------------------- values */

typedef enum { V_NONE, V_REG, V_MEM, V_CONST } VK;

typedef struct Val {
  VK k;
  Type *ty;
  rch_val v;   /* V_REG: the value; V_MEM: address of an aggregate */
  ConstVal c;  /* V_CONST */
} Val;

static Val v_reg(Type *t, rch_val v) { return (Val){V_REG, t, v, {0}}; }
static Val v_mem(Type *t, rch_val a) { return (Val){V_MEM, t, a, {0}}; }
static Val v_none(void) { return (Val){V_NONE, ty_void, 0, {0}}; }
static Val v_const(ConstVal c) { return (Val){V_CONST, c.ty, 0, c}; }
static Val v_nil(void) { return (Val){V_CONST, ty_nil, 0, {CV_NONE, 0, 0, ty_nil, false}}; }

static bool is_lit_type(Type *t) { return t == ty_ilit || t == ty_flit; }

static Type *default_type(Type *t) { return t == ty_ilit ? ty_i64 : t == ty_flit ? ty_f64 : t; }

static unsigned align_of(Type *t) { return (unsigned)(t->align ? t->align : 1); }

static rch_val load_scalar(Type *t, rch_val addr) { return rch_v1_load(B(), type_ir(t), addr, align_of(t)); }

static void store_scalar(Type *t, rch_val addr, rch_val v) { rch_v1_store(B(), type_ir(t), addr, v, align_of(t)); }

static rch_val ptr_off(rch_val p, int64_t off) {
  if (!off) return p;
  return rch_v1_ptradd(B(), p, iconst(RCH_I64, off));
}

static void copy_mem(rch_val dst, rch_val src, int64_t size) {
  if (size > 0) rch_v1_memcpy(B(), dst, src, iconst(RCH_I64, size));
}

static void zero_mem(rch_val dst, int64_t size) {
  if (size > 0) rch_v1_memset(B(), dst, iconst(RCH_I8, 0), iconst(RCH_I64, size));
}

/* Value stored at `addr` (aggregates stay in memory). */
static Val load_from(Type *t, rch_val addr) {
  if (type_is_aggregate(t)) return v_mem(t, addr);
  return v_reg(t, load_scalar(t, addr));
}

/* Materialises a constant or register value; aggregates are not scalars. */
static rch_val reg_of(Val v, Loc loc) {
  switch (v.k) {
    case V_REG:
      return v.v;
    case V_CONST: {
      Type *t = default_type(v.ty);
      if (v.c.k == CV_FLOAT) return rch_v1_fconst(B(), type_ir(t), v.c.f);
      if (v.c.k == CV_INT && t->k == TY_FLOAT) return rch_v1_fconst(B(), type_ir(t), (double)v.c.i);
      if (v.c.k == CV_NONE) return iconst(RCH_PTR, 0); /* nil */
      return iconst(type_ir(t), v.c.i);
    }
    default:
      hk_error(loc, "this value has no scalar representation");
  }
}

static ConstVal const_of_int(int64_t i, Type *t) { return (ConstVal){CV_INT, i, 0, t, false}; }

static const char *what_val(Val v) {
  return v.k == V_CONST && is_lit_type(v.ty) ? (v.ty == ty_ilit ? "integer constant" : "float constant") : type_str(v.ty);
}

/* Implicit conversion of `v` to `to`, as for assignment, arguments, returns. */
static Val coerce(Val v, Type *to, Loc loc, const char *ctx) {
  Type *from = v.ty;
  if (from == to) return v;
  if (v.k == V_CONST) {
    if (v.c.k == CV_NONE) { /* nil */
      if (to->k == TY_PTR || to->k == TY_FN) return v_reg(to, reg_of(v, loc));
      if (to->k == TY_SLICE) {
        rch_val a = temp_addr(to);
        zero_mem(a, to->size);
        return v_mem(to, a);
      }
      hk_error(loc, "cannot use nil as %s in %s", type_str(to), ctx);
    }
    if (is_lit_type(from)) {
      if (to->k == TY_INT && v.c.k == CV_INT) {
        if (!cv_fits(v.c, to)) hk_error(loc, "constant %lld overflows %s", (long long)v.c.i, type_str(to));
        v.c.ty = to;
        v.ty = to;
        return v;
      }
      if (to->k == TY_FLOAT) {
        ConstVal c = v.c;
        if (c.k == CV_INT) { c.f = (double)c.i; c.k = CV_FLOAT; }
        if (to->bits == 32) c.f = (double)(float)c.f;
        c.ty = to;
        return v_const(c);
      }
      hk_error(loc, "cannot use %s as %s in %s", what_val(v), type_str(to), ctx);
    }
  }
  if (from->k == TY_PTR && to->k == TY_PTR && to->elem == ty_void) return v_reg(to, v.v);
  hk_error(loc, "cannot use %s as %s in %s", what_val(v), type_str(to), ctx);
}

/* Settles an untyped constant on its default type (var x = 5). */
static Val settle(Val v, Loc loc) {
  if (v.k == V_CONST && v.c.k != CV_NONE && is_lit_type(v.ty)) return coerce(v, default_type(v.ty), loc, "declaration");
  if (v.k == V_CONST && v.c.k == CV_NONE) hk_error(loc, "cannot infer a type from nil");
  return v;
}
