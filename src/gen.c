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

/* Globals whose initialiser is not a scalar constant are set up by hk.init. */
static Sym **init_list;
static int ninit, capinit;
static uint32_t init_func_idx;
static bool have_init;


/* ------------------------------------------------------------ blocks, fn */

typedef struct Blk {
  rch_block *b;
  int refs; /* number of branches that target it */
} Blk;

typedef struct Local {
  const char *name;
  Type *ty;
  uint32_t slot;
  /* by_ptr: aggregate parameter living in the caller's memory; `slot` then
   * holds the pointer, because entry block arguments are only usable inside
   * the entry block */
  bool by_ptr;
  bool is_let;
  bool is_const;
  ConstVal cv;
} Local;

typedef struct Loop {
  Blk *brk, *cont; /* cont == NULL for a switch */
  int defer_mark;
  const char *label;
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
  uint32_t sret_slot;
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
static Val v_nil(void) { return (Val){V_CONST, ty_nil, 0, {.k = CV_NONE, .ty = ty_nil}}; }

static bool is_lit_type(Type *t) { return t == ty_ilit || t == ty_flit; }

static Type *default_type(Type *t) { return t == ty_ilit ? ty_i64 : t == ty_flit ? ty_f64 : t; }

static unsigned align_of(Type *t) { return (unsigned)(t->align ? t->align : 1); }

/* Load and store take the alignment as a power-of-two exponent. */
static unsigned align_log2(Type *t) {
  unsigned a = align_of(t), n = 0;
  while ((1u << n) < a) n++;
  return n;
}

static rch_val load_scalar(Type *t, rch_val addr) { return rch_v1_load(B(), type_ir(t), addr, align_log2(t)); }

static void store_scalar(Type *t, rch_val addr, rch_val v) { rch_v1_store(B(), type_ir(t), addr, v, align_log2(t)); }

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
      if (v.c.k == CV_NONE) return rch_v1_conv(B(), RCH_OP_INTTOPTR, RCH_PTR, iconst(RCH_I64, 0)); /* nil */
      return iconst(type_ir(t), v.c.i);
    }
    default:
      hk_error(loc, "this value has no scalar representation");
  }
}

static ConstVal const_of_int(int64_t i, Type *t) { return (ConstVal){.k = CV_INT, .i = i, .ty = t}; }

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

/* ---------------------------------------------------------- arithmetic */

static rch_val max_const(Type *t) {
  int bits = t->bits;
  int64_t v = t->sign ? (bits == 64 ? INT64_MAX : (((int64_t)1 << (bits - 1)) - 1)) : (bits == 64 ? -1 : (((int64_t)1 << bits) - 1));
  return iconst(type_ir(t), v);
}

static rch_val min_const(Type *t) {
  int bits = t->bits;
  int64_t v = t->sign ? (bits == 64 ? INT64_MIN : -((int64_t)1 << (bits - 1))) : 0;
  return iconst(type_ir(t), v);
}

typedef enum { ARITH_CHECKED, ARITH_WRAP, ARITH_SAT } ArithMode;

static rch_val flag_of(rch_op op, rch_type it, rch_val x, rch_val y) { return rch_v1_ovf(B(), op, it, x, y); }

/* + - * on integers of type t with the requested overflow behaviour. */
static rch_val int_addsubmul(Tok base, Type *t, rch_val x, rch_val y, ArithMode mode) {
  rch_type it = type_ir(t);
  rch_op plain = base == T_PLUS ? RCH_OP_ADD : base == T_MINUS ? RCH_OP_SUB : RCH_OP_MUL;
  rch_val r = rch_v1_binop(B(), plain, it, x, y);
  if (mode == ARITH_WRAP) return r;
  rch_op ov;
  if (base == T_PLUS) ov = t->sign ? RCH_OP_SADD_OVF : RCH_OP_UADD_OVF;
  else if (base == T_MINUS) ov = t->sign ? RCH_OP_SSUB_OVF : RCH_OP_USUB_OVF;
  else ov = t->sign ? RCH_OP_SMUL_OVF : RCH_OP_UMUL_OVF;
  rch_val f = flag_of(ov, it, x, y);
  if (mode == ARITH_CHECKED) {
    trap_if(f, TRAP_OVERFLOW);
    return r;
  }
  /* saturating: pick the bound the exact result overflowed towards */
  rch_val bound;
  if (!t->sign) bound = base == T_MINUS ? min_const(t) : max_const(t);
  else {
    rch_val zero = iconst(it, 0);
    rch_val neg;
    if (base == T_STAR) {
      rch_val xn = rch_v1_binop(B(), RCH_OP_SLT, it, x, zero);
      rch_val yn = rch_v1_binop(B(), RCH_OP_SLT, it, y, zero);
      neg = rch_v1_binop(B(), RCH_OP_XOR, RCH_I8, xn, yn);
    } else {
      neg = rch_v1_binop(B(), RCH_OP_SLT, it, x, zero);
    }
    bound = rch_v1_select(B(), it, neg, min_const(t), max_const(t));
  }
  return rch_v1_select(B(), it, f, bound, r);
}

static rch_val emit_shift(Tok op, Type *t, rch_val x, Val cnt, Loc loc) {
  rch_type it = type_ir(t);
  rch_val c;
  if (cnt.k == V_CONST) {
    if (cnt.c.k != CV_INT || cnt.c.i < 0 || cnt.c.i >= t->bits)
      hk_error(loc, "shift count out of range for %s", type_str(t));
    c = iconst(it, cnt.c.i);
  } else {
    if (!type_is_int(cnt.ty)) hk_error(loc, "shift count must be an integer, not %s", type_str(cnt.ty));
    rch_type ct = type_ir(cnt.ty);
    rch_val lim = iconst(ct, t->bits);
    rch_val ok = rch_v1_binop(B(), RCH_OP_ULT, ct, cnt.v, lim);
    trap_if(rch_v1_binop(B(), RCH_OP_XOR, RCH_I8, ok, iconst(RCH_I8, 1)), TRAP_SHIFT);
    c = cnt.v;
    if (cnt.ty->bits > t->bits) c = rch_v1_conv(B(), RCH_OP_TRUNC, it, c);
    else if (cnt.ty->bits < t->bits) c = rch_v1_conv(B(), RCH_OP_ZEXT, it, c);
  }
  rch_op o = op == T_SHL ? RCH_OP_SHL : t->sign ? RCH_OP_ASHR : RCH_OP_LSHR;
  return rch_v1_binop(B(), o, it, x, c);
}

static bool is_cmp(Tok op) {
  return op == T_EQ || op == T_NE || op == T_LT || op == T_LE || op == T_GT || op == T_GE;
}

static Val emit_compare(Tok op, Type *t, rch_val x, rch_val y, Loc loc) {
  rch_type it = type_ir(t);
  rch_val r;
  if (t->k == TY_FLOAT) {
    switch (op) {
      case T_EQ: r = rch_v1_binop(B(), RCH_OP_FCMP_EQ, it, x, y); break;
      case T_NE: r = rch_v1_binop(B(), RCH_OP_XOR, RCH_I8, rch_v1_binop(B(), RCH_OP_FCMP_EQ, it, x, y), iconst(RCH_I8, 1)); break;
      case T_LT: r = rch_v1_binop(B(), RCH_OP_FCMP_LT, it, x, y); break;
      case T_LE: r = rch_v1_binop(B(), RCH_OP_FCMP_LE, it, x, y); break;
      case T_GT: r = rch_v1_binop(B(), RCH_OP_FCMP_LT, it, y, x); break;
      default: r = rch_v1_binop(B(), RCH_OP_FCMP_LE, it, y, x); break;
    }
    return v_reg(ty_bool, r);
  }
  bool sgn = t->k == TY_INT && t->sign;
  rch_op lt = sgn ? RCH_OP_SLT : RCH_OP_ULT, le = sgn ? RCH_OP_SLE : RCH_OP_ULE;
  if ((t->k == TY_BOOL || t->k == TY_PTR || t->k == TY_FN) && op != T_EQ && op != T_NE && t->k != TY_PTR)
    hk_error(loc, "operator not defined for %s", type_str(t));
  switch (op) {
    case T_EQ: r = rch_v1_binop(B(), RCH_OP_EQ, it, x, y); break;
    case T_NE: r = rch_v1_binop(B(), RCH_OP_NE, it, x, y); break;
    case T_LT: r = rch_v1_binop(B(), lt, it, x, y); break;
    case T_LE: r = rch_v1_binop(B(), le, it, x, y); break;
    case T_GT: r = rch_v1_binop(B(), lt, it, y, x); break;
    default: r = rch_v1_binop(B(), le, it, y, x); break;
  }
  return v_reg(ty_bool, r);
}

/* Both operands get the same type; untyped constants adopt the other side. */
static void unify(Val *x, Val *y, Loc loc, const char *ctx) {
  bool xl = x->k == V_CONST && (is_lit_type(x->ty) || x->ty == ty_nil);
  bool yl = y->k == V_CONST && (is_lit_type(y->ty) || y->ty == ty_nil);
  if (xl && yl) return;
  if (xl) *x = coerce(*x, y->ty, loc, ctx);
  else if (yl) *y = coerce(*y, x->ty, loc, ctx);
  else if (x->ty != y->ty) hk_error(loc, "mismatched types %s and %s in %s", type_str(x->ty), type_str(y->ty), ctx);
}

static ArithMode mode_for(Tok op) {
  switch (op) {
    case T_PLUSW: case T_MINUSW: case T_STARW: return ARITH_WRAP;
    case T_PLUSS: case T_MINUSS: case T_STARS: return ARITH_SAT;
    default: return opts.checked ? ARITH_CHECKED : ARITH_WRAP;
  }
}

static Tok base_op(Tok op) {
  switch (op) {
    case T_PLUSW: case T_PLUSS: return T_PLUS;
    case T_MINUSW: case T_MINUSS: return T_MINUS;
    case T_STARW: case T_STARS: return T_STAR;
    default: return op;
  }
}

/* Binary operator on two evaluated operands. */
static Val emit_binary(Tok op, Val x, Val y, Loc loc) {
  if (op == T_SHL || op == T_SHR) {
    if (x.k == V_CONST && y.k == V_CONST) {
      ConstVal r;
      if (const_binary(loc, op, x.c, y.c, &r)) return v_const(r);
    }
    x = settle(x, loc);
    if (x.ty->k != TY_INT) hk_error(loc, "shift of non-integer %s", type_str(x.ty));
    return v_reg(x.ty, emit_shift(op, x.ty, reg_of(x, loc), y, loc));
  }
  unify(&x, &y, loc, "binary expression");
  if (x.k == V_CONST && y.k == V_CONST && x.c.k != CV_NONE && y.c.k != CV_NONE) {
    ConstVal r;
    if (const_binary(loc, op, x.c, y.c, &r)) return v_const(r);
    hk_error(loc, "invalid operands to constant expression");
  }
  x = settle(x, loc);
  y = settle(y, loc);
  Type *t = x.ty;
  if (t != y.ty) hk_error(loc, "mismatched types %s and %s in binary expression", type_str(t), type_str(y.ty));
  if (is_cmp(op)) {
    if (type_is_aggregate(t) || t->k == TY_VOID) hk_error(loc, "cannot compare values of type %s", type_str(t));
    return emit_compare(op, t, reg_of(x, loc), reg_of(y, loc), loc);
  }
  rch_val a = reg_of(x, loc), b = reg_of(y, loc);
  rch_type it = type_ir(t);
  if (t->k == TY_FLOAT) {
    rch_op o;
    switch (base_op(op)) {
      case T_PLUS: o = RCH_OP_FADD; break;
      case T_MINUS: o = RCH_OP_FSUB; break;
      case T_STAR: o = RCH_OP_FMUL; break;
      case T_SLASH: o = RCH_OP_FDIV; break;
      default: hk_error(loc, "operator not defined for %s", type_str(t));
    }
    if (op != base_op(op)) hk_error(loc, "wrapping and saturating operators need integers");
    return v_reg(t, rch_v1_binop(B(), o, it, a, b));
  }
  if (t->k == TY_BOOL) hk_error(loc, "operator not defined for bool");
  if (t->k != TY_INT) hk_error(loc, "operator not defined for %s", type_str(t));
  switch (base_op(op)) {
    case T_PLUS: case T_MINUS: case T_STAR:
      return v_reg(t, int_addsubmul(base_op(op), t, a, b, mode_for(op)));
    case T_SLASH: case T_PERCENT:
      if (y.k == V_CONST && y.c.i == 0) hk_error(loc, "division by zero");
      return v_reg(t, rch_v1_binop(B(), op == T_SLASH ? (t->sign ? RCH_OP_SDIV : RCH_OP_UDIV) : (t->sign ? RCH_OP_SREM : RCH_OP_UREM), it, a, b));
    case T_AMP: return v_reg(t, rch_v1_binop(B(), RCH_OP_AND, it, a, b));
    case T_PIPE: return v_reg(t, rch_v1_binop(B(), RCH_OP_OR, it, a, b));
    case T_CARET: return v_reg(t, rch_v1_binop(B(), RCH_OP_XOR, it, a, b));
    default: hk_error(loc, "unsupported operator");
  }
}

static Val emit_unary(Tok op, Val x, Loc loc) {
  if (x.k == V_CONST && x.c.k != CV_NONE) {
    ConstVal r;
    if (const_unary(loc, op, x.c, &r)) return v_const(r);
  }
  x = settle(x, loc);
  Type *t = x.ty;
  rch_val a = reg_of(x, loc);
  switch (op) {
    case T_MINUS:
      if (t->k == TY_FLOAT) return v_reg(t, rch_v1_unop(B(), RCH_OP_FNEG, type_ir(t), a));
      if (t->k != TY_INT || !t->sign) hk_error(loc, "cannot negate %s", type_str(t));
      return v_reg(t, int_addsubmul(T_MINUS, t, iconst(type_ir(t), 0), a, mode_for(T_MINUS)));
    case T_BANG:
      if (t->k != TY_BOOL) hk_error(loc, "'!' needs a bool, not %s", type_str(t));
      return v_reg(t, rch_v1_binop(B(), RCH_OP_XOR, RCH_I8, a, iconst(RCH_I8, 1)));
    case T_TILDE:
      if (t->k != TY_INT) hk_error(loc, "'~' needs an integer, not %s", type_str(t));
      return v_reg(t, rch_v1_unop(B(), RCH_OP_NOT, type_ir(t), a));
    default:
      hk_error(loc, "bad unary operator");
  }
}

/* ---------------------------------------------------------------- casts */

static Val emit_cast(Val v, Type *to, Loc loc) {
  if (v.k == V_CONST && v.c.k != CV_NONE) {
    ConstVal r;
    if (const_cast(v.c, to, &r)) return v_const(r);
  }
  v = settle(v, loc);
  Type *from = v.ty;
  if (from == to) return v;
  if (v.k == V_CONST && v.c.k == CV_NONE) return coerce(v, to, loc, "cast");
  rch_val a = reg_of(v, loc);
  bool fi = from->k == TY_INT || from->k == TY_BOOL, ti = to->k == TY_INT;
  if (fi && ti) {
    int fb = from->k == TY_BOOL ? 8 : from->bits;
    if (to->bits < fb) return v_reg(to, rch_v1_conv(B(), RCH_OP_TRUNC, type_ir(to), a));
    if (to->bits > fb) return v_reg(to, rch_v1_conv(B(), from->k == TY_INT && from->sign ? RCH_OP_SEXT : RCH_OP_ZEXT, type_ir(to), a));
    return v_reg(to, a);
  }
  if (from->k == TY_INT && to->k == TY_FLOAT)
    return v_reg(to, rch_v1_conv(B(), from->sign ? RCH_OP_SITOFP : RCH_OP_UITOFP, type_ir(to), a));
  if (from->k == TY_FLOAT && to->k == TY_INT)
    return v_reg(to, rch_v1_conv(B(), to->sign ? RCH_OP_FPTOSI : RCH_OP_FPTOUI, type_ir(to), a));
  if (from->k == TY_FLOAT && to->k == TY_FLOAT) {
    if (from->bits == to->bits) return v_reg(to, a);
    return v_reg(to, rch_v1_conv(B(), to->bits > from->bits ? RCH_OP_FPEXT : RCH_OP_FPTRUNC, type_ir(to), a));
  }
  bool fp = from->k == TY_PTR || from->k == TY_FN, tp = to->k == TY_PTR || to->k == TY_FN;
  if (fp && tp) return v_reg(to, a);
  if (fp && ti) {
    if (to->bits != 64) hk_error(loc, "pointers convert only to 64-bit integers");
    return v_reg(to, rch_v1_conv(B(), RCH_OP_PTRTOINT, RCH_I64, a));
  }
  if (from->k == TY_INT && tp) {
    if (from->bits != 64) hk_error(loc, "only 64-bit integers convert to pointers");
    return v_reg(to, rch_v1_conv(B(), RCH_OP_INTTOPTR, RCH_PTR, a));
  }
  hk_error(loc, "cannot convert %s to %s", type_str(from), type_str(to));
}

/* ------------------------------------------------------ string literals */

static Map str_pool; /* bytes -> Sym-like index holder */
static int nstr;

static uint32_t string_global(const char *s, size_t n) {
  /* the pool key embeds the length so strings with NULs stay distinct */
  char *key = xmalloc(n + 24);
  int h = snprintf(key, 24, "%zu:", n);
  memcpy(key + h, s, n);
  key[h + n] = 0;
  uint32_t *g = map_get(&str_pool, key);
  if (g) return *g;
  g = xmalloc(sizeof *g);
  *g = rch_v1_global_new(M, xasprintf("str.%d", nstr++), n ? n : 1, 1);
  rch_v1_global_set_attrs(M, *g, RCH_VIS_DEFAULT, RCH_LINK_INTERNAL, RCH_DLL_NONE, RCH_GF_CONST);
  rch_v1_global_set_init(M, *g, n ? s : "", n ? n : 1);
  map_put(&str_pool, key, g);
  return *g;
}

/* ----------------------------------------------------------- expressions */

static Val gen_expr(Expr *e);
static Val string_value(const char *s, size_t n);
static Val gen_expr_hint(Expr *e, Type *want);
static rch_val gen_addr(Expr *e, Type **ty, bool for_write);

static Sym *module_sym(Expr *x, const char *name) {
  /* `mod.name` where `mod` is an import (and not shadowed by a local) */
  if (x->k != E_IDENT || find_local(x->name) || lookup_sym(CM, x->name)) return NULL;
  Sym *ms = map_get(&CM->imports, x->name);
  if (!ms) return NULL;
  Sym *s = lookup_sym(ms->mod, name);
  if (!s) hk_error(x->loc, "module '%s' has no member '%s'", x->name, name);
  return s;
}

static Val sym_value(Sym *s, Loc loc) {
  Type *t = sym_type(s);
  switch (s->k) {
    case SYM_CONST:
      if (s->cv.k == CV_STR) return string_value(s->cv.str, (size_t)s->cv.i);
      return v_const(s->cv);
    case SYM_FN: {
      rch_val a = rch_v1_globaladdr(B(), rch_v1_sym_func(s->idx));
      return v_reg(t, a);
    }
    case SYM_GLOBAL: {
      rch_val a = rch_v1_globaladdr(B(), rch_v1_sym_global(s->idx));
      return load_from(t, a);
    }
    case SYM_TYPE:
      hk_error(loc, "type '%s' used as a value", s->name);
    default:
      hk_error(loc, "'%s' is not a value", s->name);
  }
}

static rch_val local_addr(Local *l) {
  rch_val a = rch_v1_slotaddr(B(), l->slot);
  return l->by_ptr ? load_scalar(type_ptr(l->ty), a) : a;
}

static Val local_value(Local *l) {
  if (l->is_const && l->cv.k == CV_STR) return string_value(l->cv.str, (size_t)l->cv.i);
  if (l->is_const) return v_const(l->cv);
  return load_from(l->ty, local_addr(l));
}

static Val gen_ident(Expr *e) {
  Local *l = find_local(e->name);
  if (l) return local_value(l);
  Sym *s = lookup_sym(CM, e->name);
  if (s) return sym_value(s, e->loc);
  hk_error(e->loc, "undefined name '%s'", e->name);
}

/* An enum member such as Color.Red or mod.Color.Red, if `e` is one. */
static bool enum_member(Expr *e, Val *out) {
  if (e->k != E_FIELD) return false;
  Sym *base = NULL;
  if (e->x->k == E_IDENT && !find_local(e->x->name)) base = lookup_sym(CM, e->x->name);
  else if (e->x->k == E_FIELD) base = module_sym(e->x->x, e->x->name);
  if (!base || base->k != SYM_TYPE) return false;
  sym_type(base);
  Sym *m = map_get(&base->members, e->name);
  if (!m) {
    if (base->ty && base->ty->is_enum) hk_error(e->loc, "enum '%s' has no member '%s'", base->name, e->name);
    return false;
  }
  *out = v_const(m->cv);
  return true;
}

/* Address of the aggregate designated by `x`; one pointer level is followed. */
static rch_val obj_addr(Expr *x, Type **ty, bool for_write) {
  bool lv = x->k == E_IDENT || x->k == E_FIELD || x->k == E_INDEX || (x->k == E_UNARY && x->op == T_STAR);
  if (lv) {
    Val ev;
    if (x->k == E_FIELD && enum_member(x, &ev)) hk_error(x->loc, "enum member used as an object");
    if (x->k == E_IDENT && !find_local(x->name)) {
      Sym *s = lookup_sym(CM, x->name);
      if (!s || s->k != SYM_GLOBAL) goto rvalue;
    }
    if (x->k == E_FIELD) {
      Sym *ms = module_sym(x->x, x->name);
      if (ms && ms->k != SYM_GLOBAL) goto rvalue;
    }
    rch_val a = gen_addr(x, ty, for_write);
    if ((*ty)->k == TY_PTR && (*ty)->elem->k == TY_STRUCT) {
      rch_val p = load_scalar(*ty, a);
      *ty = complete((*ty)->elem);
      return p;
    }
    return a;
  }
rvalue:;
  Val v = gen_expr(x);
  if (v.k == V_MEM) { *ty = v.ty; return v.v; }
  if (v.k == V_REG && v.ty->k == TY_PTR && v.ty->elem->k == TY_STRUCT) {
    *ty = complete(v.ty->elem);
    return v.v;
  }
  hk_error(x->loc, "%s has no fields or elements", type_str(v.ty));
}

static void check_mutable(Expr *e) {
  while (e->k == E_FIELD || e->k == E_INDEX) {
    if (e->k == E_FIELD && module_sym(e->x, e->name)) return;
    e = e->x;
  }
  if (e->k == E_IDENT) {
    Local *l = find_local(e->name);
    if (l && l->is_let) hk_error(e->loc, "cannot modify '%s': it was declared with 'let'", e->name);
    if (!l) {
      Sym *s = lookup_sym(CM, e->name);
      if (s && s->k == SYM_CONST) hk_error(e->loc, "cannot modify constant '%s'", e->name);
    }
  }
}

/* Address of an element/field/variable. For slices and arrays `*ty` is the
 * element type of the designated element. */
static rch_val gen_addr(Expr *e, Type **ty, bool for_write) {
  switch (e->k) {
    case E_IDENT: {
      Local *l = find_local(e->name);
      if (l) {
        if (l->is_const && l->cv.k == CV_STR && !for_write) { /* indexing or slicing a string constant */
          Val v = string_value(l->cv.str, (size_t)l->cv.i);
          *ty = v.ty;
          return v.v;
        }
        if (l->is_const) hk_error(e->loc, for_write ? "cannot modify constant '%s'" : "cannot take the address of constant '%s'", e->name);
        if (for_write) check_mutable(e);
        *ty = l->ty;
        return local_addr(l);
      }
      Sym *s = lookup_sym(CM, e->name);
      if (s && s->k == SYM_GLOBAL) {
        *ty = sym_type(s);
        return rch_v1_globaladdr(B(), rch_v1_sym_global(s->idx));
      }
      if (s && s->k == SYM_CONST && !for_write && (sym_type(s), s->cv.k == CV_STR)) {
        Val v = string_value(s->cv.str, (size_t)s->cv.i);
        *ty = v.ty;
        return v.v;
      }
      if (!s) hk_error(e->loc, "undefined name '%s'", e->name);
      if (s->k == SYM_CONST) hk_error(e->loc, for_write ? "cannot modify constant '%s'" : "cannot take the address of constant '%s'", e->name);
      hk_error(e->loc, "cannot take the address of '%s'", e->name);
    }
    case E_FIELD: {
      Sym *ms = module_sym(e->x, e->name);
      if (ms) {
        if (ms->k != SYM_GLOBAL) hk_error(e->loc, "cannot take the address of '%s.%s'", e->x->name, e->name);
        *ty = sym_type(ms);
        return rch_v1_globaladdr(B(), rch_v1_sym_global(ms->idx));
      }
      if (for_write) check_mutable(e);
      Type *ot;
      rch_val base = obj_addr(e->x, &ot, for_write);
      if (ot->k == TY_SLICE) {
        if (!strcmp(e->name, "ptr")) { *ty = type_ptr(ot->elem); return base; }
        if (!strcmp(e->name, "len")) { *ty = ty_i64; return ptr_off(base, 8); }
        hk_error(e->loc, "slices have fields 'ptr' and 'len', not '%s'", e->name);
      }
      if (ot->k != TY_STRUCT) hk_error(e->loc, "%s has no field '%s'", type_str(ot), e->name);
      complete(ot);
      SField *f = struct_field(ot, e->name);
      if (!f) hk_error(e->loc, "struct '%s' has no field '%s'", ot->name, e->name);
      *ty = f->ty;
      return ptr_off(base, f->off);
    }
    case E_INDEX: {
      if (for_write) check_mutable(e);
      /* pointer indexing is unchecked */
      Val bv;
      Type *bt;
      rch_val base;
      rch_val len = 0;
      bool has_len = false;
      bool lv = e->x->k == E_IDENT || e->x->k == E_FIELD || e->x->k == E_INDEX || (e->x->k == E_UNARY && e->x->op == T_STAR);
      if (lv) {
        Type *ot;
        Val ev;
        bool is_ptr_val = false;
        if (e->x->k == E_FIELD && enum_member(e->x, &ev)) hk_error(e->x->loc, "cannot index an enum member");
        rch_val a = gen_addr(e->x, &ot, for_write);
        if (ot->k == TY_PTR) { is_ptr_val = true; base = load_scalar(ot, a); bt = ot; }
        else { bt = ot; base = a; }
        (void)is_ptr_val;
      } else {
        bv = gen_expr(e->x);
        bt = bv.ty;
        base = bv.v;
        if (bv.k == V_CONST) hk_error(e->loc, "cannot index a constant");
      }
      rch_val data;
      Type *et;
      if (bt->k == TY_ARRAY) { data = base; et = bt->elem; len = iconst(RCH_I64, bt->len); has_len = true; }
      else if (bt->k == TY_SLICE) {
        data = load_scalar(type_ptr(bt->elem), base);
        len = load_scalar(ty_i64, ptr_off(base, 8));
        has_len = true;
        et = bt->elem;
      } else if (bt->k == TY_PTR) { data = base; et = bt->elem; }
      else hk_error(e->loc, "cannot index %s", type_str(bt));
      if (et == ty_void) hk_error(e->loc, "cannot index a pointer to void");
      complete(et);
      Val iv = gen_expr(e->y);
      Type *it = iv.k == V_CONST ? ty_i64 : iv.ty;
      if (iv.k == V_CONST && iv.c.k != CV_INT) hk_error(e->y->loc, "index must be an integer, not %s", what_val(iv));
      if (iv.k == V_CONST && iv.c.i < 0) hk_error(e->y->loc, "index must not be negative");
      if (iv.k == V_CONST && bt->k == TY_ARRAY && iv.c.i >= bt->len) hk_error(e->y->loc, "index %lld is out of range for %s", (long long)iv.c.i, type_str(bt));
      if (it->k != TY_INT) hk_error(e->y->loc, "index must be an integer, not %s", type_str(it));
      rch_val idx = iv.k == V_CONST ? iconst(RCH_I64, iv.c.i) : iv.v;
      if (it->bits < 64) idx = rch_v1_conv(B(), it->sign ? RCH_OP_SEXT : RCH_OP_ZEXT, RCH_I64, idx);
      if (has_len && opts.bounds && !(iv.k == V_CONST && bt->k == TY_ARRAY)) {
        rch_val inb = rch_v1_binop(B(), RCH_OP_ULT, RCH_I64, idx, len);
        trap_if(rch_v1_binop(B(), RCH_OP_XOR, RCH_I8, inb, iconst(RCH_I8, 1)), TRAP_BOUNDS);
      }
      *ty = et;
      rch_val off = et->size == 1 ? idx : rch_v1_binop(B(), RCH_OP_MUL, RCH_I64, idx, iconst(RCH_I64, et->size));
      return rch_v1_ptradd(B(), data, off);
    }
    case E_UNARY:
      if (e->op == T_STAR) {
        Val p = gen_expr(e->x);
        if (p.ty->k != TY_PTR) hk_error(e->loc, "cannot dereference %s", type_str(p.ty));
        if (p.ty->elem == ty_void) hk_error(e->loc, "cannot dereference a pointer to void");
        *ty = complete(p.ty->elem);
        return reg_of(p, e->loc);
      }
      break;
    default:
      break;
  }
  /* aggregate rvalues (calls, literals) can be addressed as temporaries */
  Val v = gen_expr(e);
  if (v.k == V_MEM) {
    if (for_write) hk_error(e->loc, "cannot assign to this expression");
    *ty = v.ty;
    return v.v;
  }
  hk_error(e->loc, "cannot take the address of this expression");
}

/* ----------------------------------------------------------------- calls */

static rch_sig ir_sig(Type *ft, Loc loc) {
  rch_type ps[64];
  size_t n = 0;
  bool sret = type_is_aggregate(ft->ret);
  if (sret) ps[n++] = RCH_PTR;
  if (ft->nparams + 1 >= 64) hk_error(loc, "too many parameters");
  for (int i = 0; i < ft->nparams; i++) ps[n++] = type_is_aggregate(ft->params[i]) ? RCH_PTR : type_ir(ft->params[i]);
  rch_type ret = sret ? RCH_VOID : type_ir(ft->ret);
  if (ft->variadic) return rch_v1_sig_new_va(M, ret, ps, n, n);
  return rch_v1_sig_new(M, ret, ps, n);
}

static void store_val(Type *t, rch_val addr, Val v, Loc loc) {
  if (type_is_aggregate(t)) {
    if (v.k != V_MEM) hk_error(loc, "cannot store this value into %s", type_str(t));
    copy_mem(addr, v.v, t->size);
  } else {
    store_scalar(t, addr, reg_of(v, loc));
  }
}

static Val gen_builtin(Expr *e, const char *name, bool *handled) {
  *handled = true;
  ExprVec *a = &e->args;
  Loc loc = e->loc;
  if (!strcmp(name, "len")) {
    if (a->n != 1) hk_error(loc, "len takes one argument");
    Type *t;
    Expr *x = a->p[0];
    if (x->k == E_STR) return v_const(const_of_int((int64_t)x->slen, ty_ilit));
    Val v = gen_expr(x);
    t = v.ty;
    if (t->k == TY_ARRAY) return v_const(const_of_int(t->len, ty_ilit));
    if (t->k == TY_SLICE) return v_reg(ty_i64, load_scalar(ty_i64, ptr_off(v.v, 8)));
    hk_error(loc, "len needs a slice or an array, not %s", type_str(t));
  }
  if (!strcmp(name, "slice")) { /* slice(p, n): a slice over n elements at p */
    if (a->n != 2) hk_error(loc, "slice takes a pointer and a length");
    Val p = gen_expr(a->p[0]);
    if (p.ty->k != TY_PTR || p.ty->elem == ty_void) hk_error(a->p[0]->loc, "slice needs a typed pointer, not %s", type_str(p.ty));
    Val n = coerce(gen_expr(a->p[1]), ty_i64, a->p[1]->loc, "slice length");
    Type *st = type_slice(complete(p.ty->elem));
    rch_val s = temp_addr(st);
    store_scalar(p.ty, s, reg_of(p, loc));
    store_scalar(ty_i64, ptr_off(s, 8), reg_of(n, loc));
    return v_mem(st, s);
  }
  if (!strcmp(name, "trap") || !strcmp(name, "unreachable")) {
    if (a->n != 0) hk_error(loc, "%s takes no arguments", name);
    rch_builder *b = B();
    if (!strcmp(name, "trap")) rch_v1_trap(b, TRAP_PANIC);
    else rch_v1_trap(b, TRAP_UNREACHABLE);
    F.term = true;
    return v_none();
  }
  static const struct { const char *n; rch_op op; } fmath[] = {
    {"sqrt", RCH_OP_FSQRT}, {"fabs", RCH_OP_FABS}, {"floor", RCH_OP_FFLOOR},
    {"ceil", RCH_OP_FCEIL}, {"trunc", RCH_OP_FTRUNC}, {"round", RCH_OP_FNEAREST},
  };
  for (size_t i = 0; i < sizeof fmath / sizeof *fmath; i++) {
    if (strcmp(name, fmath[i].n)) continue;
    if (a->n != 1) hk_error(loc, "%s takes one argument", name);
    Val v = settle(gen_expr(a->p[0]), loc);
    if (v.ty->k != TY_FLOAT) hk_error(loc, "%s needs a float, not %s", name, type_str(v.ty));
    return v_reg(v.ty, rch_v1_unop(B(), fmath[i].op, type_ir(v.ty), reg_of(v, loc)));
  }
  static const struct { const char *n; rch_op op; } bits[] = {
    {"popcount", RCH_OP_CTPOP}, {"clz", RCH_OP_CLZ}, {"ctz", RCH_OP_CTZ}, {"bswap", RCH_OP_BSWAP},
  };
  for (size_t i = 0; i < sizeof bits / sizeof *bits; i++) {
    if (strcmp(name, bits[i].n)) continue;
    if (a->n != 1) hk_error(loc, "%s takes one argument", name);
    Val v = settle(gen_expr(a->p[0]), loc);
    if (v.ty->k != TY_INT) hk_error(loc, "%s needs an integer, not %s", name, type_str(v.ty));
    return v_reg(v.ty, rch_v1_unop(B(), bits[i].op, type_ir(v.ty), reg_of(v, loc)));
  }
  *handled = false;
  return v_none();
}

static Val promote_vararg(Val v, Loc loc) {
  v = settle(v, loc);
  if (type_is_aggregate(v.ty)) hk_error(loc, "aggregates cannot be passed to variadic parameters");
  if (v.ty->k == TY_FLOAT && v.ty->bits == 32) return emit_cast(v, ty_f64, loc);
  if (v.ty->k == TY_BOOL) return emit_cast(v, ty_i32, loc);
  if (v.ty->k == TY_INT && v.ty->bits < 32) return emit_cast(v, v.ty->sign ? ty_i32 : ty_u32, loc);
  return v;
}

static Val gen_call(Expr *e) {
  Loc loc = e->loc;
  Expr *callee = e->x;
  Sym *target = NULL;
  Val fnval = {0};
  Val selfv = {0};
  bool has_self = false;
  Type *ft;
  if (callee->k == E_IDENT && !find_local(callee->name)) {
    Sym *s = lookup_sym(CM, callee->name);
    if (s && s->k == SYM_FN) target = s;
    else if (!s) {
      bool handled;
      Val r = gen_builtin(e, callee->name, &handled);
      if (handled) return r;
      hk_error(callee->loc, "undefined function '%s'", callee->name);
    }
  } else if (callee->k == E_FIELD) {
    Sym *s = module_sym(callee->x, callee->name);
    Val ev;
    if (s && s->k == SYM_FN) target = s;
    else if (!s && !enum_member(callee, &ev)) {
      /* x.name(...): a function-pointer field, or a method of x's struct type */
      Type *ot;
      rch_val base = obj_addr(callee->x, &ot, false);
      if (ot->k != TY_STRUCT) hk_error(callee->loc, "%s has no methods", type_str(ot));
      complete(ot);
      SField *f = struct_field(ot, callee->name);
      if (f) {
        fnval = load_from(f->ty, ptr_off(base, f->off));
      } else {
        Sym *ms = lookup_sym(ot->mod, xasprintf("%s.%s", ot->name, callee->name));
        if (!ms) hk_error(callee->loc, "struct '%s' has no field or method '%s'", ot->name, callee->name);
        target = ms;
        Type *mt = sym_type(ms);
        if (mt->nparams < 1) hk_error(callee->loc, "method '%s' has no receiver", callee->name);
        Type *rt = mt->params[0];
        if (rt->k == TY_PTR && rt->elem == ot) selfv = v_reg(rt, base);
        else if (rt == ot) selfv = v_mem(ot, base);
        else hk_error(callee->loc, "method '%s' has receiver %s, not %s", callee->name, type_str(rt), type_str(ot));
        has_self = true;
      }
    }
  }
  if (target) ft = sym_type(target);
  else {
    if (fnval.k == V_NONE) fnval = gen_expr(callee);
    if (fnval.ty->k != TY_FN) hk_error(callee->loc, "cannot call a value of type %s", type_str(fnval.ty));
    ft = fnval.ty;
  }
  if (target && target->decl->is_extern) {
    for (int i = 0; i < ft->nparams; i++)
      if (type_is_aggregate(ft->params[i])) hk_error(loc, "extern function '%s' cannot take aggregates by value", target->name);
    if (type_is_aggregate(ft->ret)) hk_error(loc, "extern function '%s' cannot return an aggregate", target->name);
  }
  int nargs = e->args.n + (has_self ? 1 : 0);
  if (nargs < ft->nparams || (!ft->variadic && nargs > ft->nparams))
    hk_error(loc, "wrong number of arguments: expected %d, got %d", ft->nparams - (has_self ? 1 : 0), e->args.n);
  rch_val args[80];
  size_t n = 0;
  rch_val sret_addr = 0;
  if (type_is_aggregate(ft->ret)) {
    sret_addr = temp_addr(ft->ret);
    args[n++] = sret_addr;
  }
  for (int i = 0; i < nargs; i++) {
    if (n >= 78) hk_error(loc, "too many arguments");
    Expr *ae = (i == 0 && has_self) ? callee : e->args.p[i - (has_self ? 1 : 0)];
    Val v = (i == 0 && has_self) ? selfv : gen_expr_hint(ae, i < ft->nparams ? ft->params[i] : NULL);
    if (i < ft->nparams) {
      Type *pt = ft->params[i];
      v = coerce(v, pt, ae->loc, "argument");
      if (type_is_aggregate(pt)) {
        rch_val tmp = temp_addr(pt); /* the callee owns its copy */
        copy_mem(tmp, v.v, pt->size);
        args[n++] = tmp;
      } else {
        args[n++] = reg_of(v, ae->loc);
      }
    } else {
      v = promote_vararg(v, ae->loc);
      args[n++] = reg_of(v, ae->loc);
    }
  }
  rch_val r;
  if (target) r = rch_v1_call(B(), target->idx, args, n);
  else r = rch_v1_call_indirect(B(), reg_of(fnval, loc), ir_sig(ft, loc), args, n);
  if (type_is_aggregate(ft->ret)) return v_mem(ft->ret, sret_addr);
  if (ft->ret == ty_void) return v_none();
  return v_reg(ft->ret, r);
}

/* --------------------------------------------------------- literals etc. */

static Val gen_structlit(Expr *e) {
  Type *t = complete(resolve_type(CM, e->type));
  if (t->k != TY_STRUCT) hk_error(e->loc, "%s is not a struct type", type_str(t));
  rch_val a = temp_addr(t);
  zero_mem(a, t->size);
  bool *seen = xcalloc((size_t)(t->nfields + 1));
  for (int i = 0; i < e->fields.n; i++) {
    FieldInit *fi = &e->fields.p[i];
    SField *f = struct_field(t, fi->name);
    if (!f) hk_error(fi->loc, "struct '%s' has no field '%s'", t->name, fi->name);
    int idx = (int)(f - t->fields);
    if (seen[idx]) hk_error(fi->loc, "field '%s' is initialised twice", fi->name);
    seen[idx] = true;
    Val v = coerce(gen_expr(fi->value), f->ty, fi->loc, "struct literal");
    store_val(f->ty, ptr_off(a, f->off), v, fi->loc);
  }
  return v_mem(t, a);
}

static Val gen_arraylit(Expr *e) {
  Type *t = resolve_type(CM, e->type);
  Type *elem = complete(t->elem);
  int64_t n = e->args.n;
  Type *arr = t->k == TY_ARRAY ? t : type_array(elem, n);
  if (t->k == TY_ARRAY && n > t->len) hk_error(e->loc, "too many elements in %s literal", type_str(t));
  rch_val a = temp_addr(arr);
  if (n < arr->len) zero_mem(a, arr->size);
  for (int i = 0; i < e->args.n; i++) {
    Val v = coerce(gen_expr(e->args.p[i]), elem, e->args.p[i]->loc, "array literal");
    store_val(elem, ptr_off(a, elem->size * i), v, e->args.p[i]->loc);
  }
  if (t->k == TY_ARRAY) return v_mem(t, a);
  rch_val s = temp_addr(t);
  store_scalar(type_ptr(elem), s, a);
  store_scalar(ty_i64, ptr_off(s, 8), iconst(RCH_I64, n));
  return v_mem(t, s);
}

static Val string_value(const char *s, size_t n) {
  Type *st = type_slice(ty_u8);
  uint32_t g = string_global(s, n);
  rch_val a = temp_addr(st);
  store_scalar(type_ptr(ty_u8), a, rch_v1_globaladdr(B(), rch_v1_sym_global(g)));
  store_scalar(ty_i64, ptr_off(a, 8), iconst(RCH_I64, (int64_t)n));
  return v_mem(st, a);
}

static Val gen_string(Expr *e) { return string_value(e->str, e->slen); }

static Val gen_slice_expr(Expr *e) {
  Type *ot;
  rch_val data, len;
  Type *et;
  bool lv = e->x->k == E_IDENT || e->x->k == E_FIELD || e->x->k == E_INDEX || (e->x->k == E_UNARY && e->x->op == T_STAR);
  rch_val base;
  Type *bt;
  if (lv) {
    base = gen_addr(e->x, &bt, false);
  } else {
    Val bv = gen_expr(e->x);
    if (bv.k != V_MEM) hk_error(e->loc, "cannot slice %s", type_str(bv.ty));
    bt = bv.ty;
    base = bv.v;
  }
  (void)ot;
  if (bt->k == TY_ARRAY) { data = base; len = iconst(RCH_I64, bt->len); et = bt->elem; }
  else if (bt->k == TY_SLICE) {
    data = load_scalar(type_ptr(bt->elem), base);
    len = load_scalar(ty_i64, ptr_off(base, 8));
    et = bt->elem;
  } else hk_error(e->loc, "cannot slice %s", type_str(bt));
  complete(et);
  rch_val lo = 0, hi = len;
  bool have_lo = e->y != NULL;
  if (!have_lo) lo = iconst(RCH_I64, 0);
  if (e->y) {
    Val v = coerce(gen_expr(e->y), ty_i64, e->y->loc, "slice bound");
    lo = reg_of(v, e->y->loc);
  }
  if (e->z) {
    Val v = coerce(gen_expr(e->z), ty_i64, e->z->loc, "slice bound");
    hi = reg_of(v, e->z->loc);
  }
  if (opts.bounds) {
    rch_val ok1 = rch_v1_binop(B(), RCH_OP_ULE, RCH_I64, lo, hi);
    rch_val ok2 = rch_v1_binop(B(), RCH_OP_ULE, RCH_I64, hi, len);
    rch_val ok = rch_v1_binop(B(), RCH_OP_AND, RCH_I8, ok1, ok2);
    trap_if(rch_v1_binop(B(), RCH_OP_XOR, RCH_I8, ok, iconst(RCH_I8, 1)), TRAP_BOUNDS);
  }
  Type *st = type_slice(et);
  rch_val off = et->size == 1 ? lo : rch_v1_binop(B(), RCH_OP_MUL, RCH_I64, lo, iconst(RCH_I64, et->size));
  rch_val s = temp_addr(st);
  store_scalar(type_ptr(et), s, rch_v1_ptradd(B(), data, off));
  store_scalar(ty_i64, ptr_off(s, 8), rch_v1_binop(B(), RCH_OP_SUB, RCH_I64, hi, lo));
  return v_mem(st, s);
}

static Val gen_logic(Expr *e) {
  Val x = coerce(gen_expr(e->x), ty_bool, e->x->loc, "logical expression");
  rch_type i8 = RCH_I8;
  Blk *rhs = blk_new(0, NULL), *join = blk_new(1, &i8);
  rch_val xv = reg_of(x, e->x->loc);
  rch_builder *b = B();
  rhs->refs++;
  join->refs++;
  if (e->op == T_ANDAND) rch_v1_brif(b, xv, rhs->b, NULL, 0, join->b, &xv, 1);
  else rch_v1_brif(b, xv, join->b, &xv, 1, rhs->b, NULL, 0);
  F.term = true;
  blk_start(rhs);
  Val y = coerce(gen_expr(e->y), ty_bool, e->y->loc, "logical expression");
  rch_val yv = reg_of(y, e->y->loc);
  br(join, &yv, 1);
  blk_start(join);
  /* block arguments are only visible inside their block; copy into a plain value */
  rch_val arg = rch_v1_block_arg(join->b, 0);
  return v_reg(ty_bool, rch_v1_binop(B(), RCH_OP_OR, RCH_I8, arg, iconst(RCH_I8, 0)));
}

static Val gen_ptr_arith(Tok op, Val p, Val n, Loc loc) {
  Type *et = p.ty->elem;
  int64_t sz = et == ty_void ? 1 : complete(et)->size;
  n = settle(n, loc);
  if (n.ty->k != TY_INT) hk_error(loc, "pointer arithmetic needs an integer offset");
  rch_val off = reg_of(n, loc);
  if (n.ty->bits < 64) off = rch_v1_conv(B(), n.ty->sign ? RCH_OP_SEXT : RCH_OP_ZEXT, RCH_I64, off);
  if (sz != 1) off = rch_v1_binop(B(), RCH_OP_MUL, RCH_I64, off, iconst(RCH_I64, sz));
  if (op == T_MINUS) off = rch_v1_unop(B(), RCH_OP_NEG, RCH_I64, off);
  return v_reg(p.ty, rch_v1_ptradd(B(), reg_of(p, loc), off));
}

static bool is_tuple(Type *t) { return t->k == TY_STRUCT && !t->decl && t->name && t->name[0] == '('; }

/* (a, b, ...) built element by element; `want` (optional) supplies the element types. */
static Val gen_tuple(Expr *e, Type *want) {
  int n = e->args.n;
  if (want && (!is_tuple(want) || want->nfields != n)) want = NULL;
  Val *vals = xmalloc(sizeof(Val) * (size_t)n);
  Type **ts = xmalloc(sizeof(Type *) * (size_t)n);
  for (int i = 0; i < n; i++) {
    Val v = gen_expr(e->args.p[i]);
    if (v.k == V_NONE) hk_error(e->args.p[i]->loc, "this expression has no value");
    v = want ? coerce(v, want->fields[i].ty, e->args.p[i]->loc, "tuple element") : settle(v, e->args.p[i]->loc);
    vals[i] = v;
    ts[i] = v.ty;
  }
  Type *tt = want ? want : type_tuple(ts, n);
  rch_val a = temp_addr(tt);
  zero_mem(a, tt->size); /* padding must be defined: the whole tuple gets copied around */
  for (int i = 0; i < n; i++) store_val(tt->fields[i].ty, ptr_off(a, tt->fields[i].off), vals[i], e->args.p[i]->loc);
  return v_mem(tt, a);
}

/* gen_expr with a type hint for tuple literals. */
static Val gen_expr_hint(Expr *e, Type *want) {
  if (e->k == E_TUPLE) return gen_tuple(e, want);
  return gen_expr(e);
}

static Val gen_expr(Expr *e) {
  switch (e->k) {
    case E_TUPLE:
      return gen_tuple(e, NULL);
    case E_INT: {
      ConstVal c = const_of_int((int64_t)e->ival, ty_ilit);
      c.big = e->ival > (uint64_t)INT64_MAX;
      return v_const(c);
    }
    case E_CHAR:
      return v_const(const_of_int((int64_t)e->ival, ty_ilit));
    case E_FLOAT:
      return v_const((ConstVal){.k = CV_FLOAT, .f = e->fval, .ty = ty_flit});
    case E_BOOL:
      return v_const((ConstVal){.k = CV_BOOL, .i = (int64_t)e->ival, .ty = ty_bool});
    case E_NIL:
      return v_nil();
    case E_STR:
      return gen_string(e);
    case E_IDENT:
      return gen_ident(e);
    case E_SIZEOF: case E_ALIGNOF: {
      Type *t = complete(resolve_type(CM, e->type));
      return v_const(const_of_int(e->k == E_SIZEOF ? t->size : t->align, ty_ilit));
    }
    case E_STRUCTLIT:
      return gen_structlit(e);
    case E_ARRAYLIT:
      return gen_arraylit(e);
    case E_CALL:
      return gen_call(e);
    case E_SLICE:
      return gen_slice_expr(e);
    case E_CAST: {
      Type *to = complete(resolve_type(CM, e->type));
      return emit_cast(gen_expr(e->x), to, e->loc);
    }
    case E_FIELD: {
      Val ev;
      if (enum_member(e, &ev)) return ev;
      Sym *ms = module_sym(e->x, e->name);
      if (ms && ms->k != SYM_GLOBAL) return sym_value(ms, e->loc);
      Type *t;
      rch_val a = gen_addr(e, &t, false);
      return load_from(t, a);
    }
    case E_INDEX: {
      Type *t;
      rch_val a = gen_addr(e, &t, false);
      return load_from(t, a);
    }
    case E_UNARY:
      if (e->op == T_STAR) {
        Type *t;
        rch_val a = gen_addr(e, &t, false);
        return load_from(t, a);
      }
      if (e->op == T_AMP) {
        Type *t;
        rch_val a;
        if (e->x->k == E_STRUCTLIT || e->x->k == E_ARRAYLIT) {
          Val v = gen_expr(e->x);
          t = v.ty;
          a = v.v;
        } else {
          a = gen_addr(e->x, &t, true);
        }
        return v_reg(type_ptr(t), a);
      }
      return emit_unary(e->op, gen_expr(e->x), e->loc);
    case E_BINARY: {
      if (e->op == T_ANDAND || e->op == T_OROR) return gen_logic(e);
      Val x = gen_expr(e->x);
      Val y = gen_expr(e->y);
      if (x.ty->k == TY_PTR && (e->op == T_PLUS || e->op == T_MINUS) && y.ty->k != TY_PTR && y.ty->k != TY_NIL)
        return gen_ptr_arith(e->op, x, y, e->loc);
      if (x.ty->k == TY_PTR && y.ty->k == TY_PTR && e->op == T_MINUS && x.ty == y.ty) {
        int64_t sz = x.ty->elem == ty_void ? 1 : complete(x.ty->elem)->size;
        rch_val d = rch_v1_binop(B(), RCH_OP_SUB, RCH_I64, rch_v1_conv(B(), RCH_OP_PTRTOINT, RCH_I64, x.v), rch_v1_conv(B(), RCH_OP_PTRTOINT, RCH_I64, y.v));
        if (sz != 1) d = rch_v1_binop(B(), RCH_OP_SDIV, RCH_I64, d, iconst(RCH_I64, sz));
        return v_reg(ty_i64, d);
      }
      return emit_binary(e->op, x, y, e->loc);
    }
  }
  hk_error(e->loc, "unsupported expression");
}

/* ------------------------------------------------------------ statements */

static void gen_stmt(Stmt *s);

static void gen_block_stmts(StmtVec *v) {
  for (int i = 0; i < v->n; i++) gen_stmt(v->p[i]);
}

static void emit_defers(int from) {
  for (int i = F.ndefers - 1; i >= from; i--) gen_expr(F.defers[i]);
}

static void br_open(Blk *to) {
  if (!F.term) br(to, NULL, 0);
}

static rch_val zero_scalar(Type *t) {
  if (t->k == TY_FLOAT) return rch_v1_fconst(B(), type_ir(t), 0.0);
  return iconst(type_ir(t), 0);
}

static rch_val cond_reg(Expr *e) {
  Val c = coerce(gen_expr(e), ty_bool, e->loc, "condition");
  return reg_of(c, e->loc);
}

static Tok assign_base(Tok t) {
  switch (t) {
    case T_ADD_ASSIGN: return T_PLUS;
    case T_SUB_ASSIGN: return T_MINUS;
    case T_MUL_ASSIGN: return T_STAR;
    case T_DIV_ASSIGN: return T_SLASH;
    case T_REM_ASSIGN: return T_PERCENT;
    case T_AND_ASSIGN: return T_AMP;
    case T_OR_ASSIGN: return T_PIPE;
    case T_XOR_ASSIGN: return T_CARET;
    case T_SHL_ASSIGN: return T_SHL;
    case T_PLUSW_ASSIGN: return T_PLUSW;
    case T_MINUSW_ASSIGN: return T_MINUSW;
    case T_STARW_ASSIGN: return T_STARW;
    case T_PLUSS_ASSIGN: return T_PLUSS;
    case T_MINUSS_ASSIGN: return T_MINUSS;
    case T_STARS_ASSIGN: return T_STARS;
    default: return T_SHR;
  }
}

static void gen_var(Stmt *s) {
  Type *t = s->type ? complete(resolve_type(CM, s->type)) : NULL;
  Val v = {0};
  bool has = s->e != NULL;
  if (has) {
    v = gen_expr_hint(s->e, t);
    if (v.k == V_NONE) hk_error(s->e->loc, "this expression has no value");
    if (t) v = coerce(v, t, s->e->loc, "declaration");
    else {
      v = settle(v, s->e->loc);
      t = v.ty;
    }
  }
  if (t == ty_void) hk_error(s->loc, "variable '%s' cannot be void", s->name);
  if (!strcmp(s->name, "_")) hk_error(s->loc, "'_' cannot be declared as a variable");
  Local *l = add_local(s->loc, s->name, t);
  l->is_let = s->is_let;
  l->slot = new_slot(t);
  rch_val a = rch_v1_slotaddr(B(), l->slot);
  if (!has) {
    if (type_is_aggregate(t)) zero_mem(a, t->size);
    else store_scalar(t, a, zero_scalar(t));
  } else {
    store_val(t, a, v, s->loc);
  }
}

static void gen_const_stmt(Stmt *s) {
  if (s->e->k == E_STR) { /* string constants are kept as bytes and materialised on use */
    Local *l = add_local(s->loc, s->name, type_slice(ty_u8));
    l->is_const = true;
    l->cv = (ConstVal){.k = CV_STR, .i = (int64_t)s->e->slen, .str = s->e->str, .ty = l->ty};
    return;
  }
  Val v = gen_expr(s->e);
  if (v.k != V_CONST || v.c.k == CV_NONE) hk_error(s->e->loc, "initialiser of const '%s' is not a constant", s->name);
  if (s->type) v = coerce(v, resolve_type(CM, s->type), s->e->loc, "const declaration");
  Local *l = add_local(s->loc, s->name, v.ty);
  l->is_const = true;
  l->cv = v.c;
}

static void gen_assign(Stmt *s) {
  if (s->op == T_ASSIGN && s->e->k == E_IDENT && !strcmp(s->e->name, "_")) {
    gen_expr(s->rhs);
    return;
  }
  if (s->op == T_ASSIGN) {
    Val v = gen_expr(s->rhs);
    Type *t;
    rch_val a = gen_addr(s->e, &t, true);
    v = coerce(v, t, s->rhs->loc, "assignment");
    store_val(t, a, v, s->loc);
    return;
  }
  Type *t;
  rch_val a = gen_addr(s->e, &t, true);
  if (type_is_aggregate(t)) hk_error(s->loc, "operator assignment needs a scalar, not %s", type_str(t));
  Val cur = v_reg(t, load_scalar(t, a));
  Val rhs = gen_expr(s->rhs);
  Tok op = assign_base(s->op);
  Val r;
  if (t->k == TY_PTR && (op == T_PLUS || op == T_MINUS)) r = gen_ptr_arith(op, cur, rhs, s->loc);
  else r = emit_binary(op, cur, rhs, s->loc);
  r = coerce(r, t, s->loc, "assignment");
  store_scalar(t, a, reg_of(r, s->loc));
}

/* a, b := f()   a, b = b, a */
static void gen_destruct(Stmt *s) {
  int n = s->lhs.n;
  Val *vals = xmalloc(sizeof(Val) * (size_t)n);
  Type **ts = xmalloc(sizeof(Type *) * (size_t)n);
  if (s->e->k == E_TUPLE) { /* parallel evaluation of the right-hand sides */
    if (s->e->args.n != n) hk_error(s->loc, "%d names but %d values", n, s->e->args.n);
    for (int i = 0; i < n; i++) {
      Val v = gen_expr(s->e->args.p[i]);
      if (v.k == V_NONE) hk_error(s->e->args.p[i]->loc, "this expression has no value");
      v = settle(v, s->e->args.p[i]->loc);
      if (type_is_aggregate(v.ty)) { /* snapshot, so a later assignment cannot change it */
        rch_val tmp = temp_addr(v.ty);
        copy_mem(tmp, v.v, v.ty->size);
        v = v_mem(v.ty, tmp);
      } else if (v.k == V_REG) {
        rch_val tmp = rch_v1_slotaddr(B(), new_slot(v.ty));
        store_scalar(v.ty, tmp, v.v);
        v = v_reg(v.ty, load_scalar(v.ty, tmp));
      }
      vals[i] = v;
      ts[i] = v.ty;
    }
  } else {
    Val t = gen_expr(s->e);
    if (t.k != V_MEM || !is_tuple(t.ty) || t.ty->nfields != n)
      hk_error(s->e->loc, "cannot unpack %s into %d names", type_str(t.ty), n);
    for (int i = 0; i < n; i++) {
      SField *f = &t.ty->fields[i];
      vals[i] = load_from(f->ty, ptr_off(t.v, f->off));
      ts[i] = f->ty;
    }
  }
  for (int i = 0; i < n; i++) {
    Expr *l = s->lhs.p[i];
    bool blank = l->k == E_IDENT && !strcmp(l->name, "_");
    if (s->op == T_DEFINE) {
      if (l->k != E_IDENT) hk_error(l->loc, "the left side of ':=' must be names");
      if (blank) continue;
      Local *lc = add_local(l->loc, l->name, ts[i]);
      lc->slot = new_slot(ts[i]);
      store_val(ts[i], rch_v1_slotaddr(B(), lc->slot), vals[i], l->loc);
    } else {
      if (blank) continue;
      Type *t;
      rch_val a = gen_addr(l, &t, true);
      store_val(t, a, coerce(vals[i], t, l->loc, "assignment"), l->loc);
    }
  }
}

static void gen_if(Stmt *s) {
  if (s->init) {
    scope_push(); /* names from the init statement live until the end of the if */
    gen_stmt(s->init);
  }
  rch_val c = cond_reg(s->e);
  Blk *thenb = blk_new(0, NULL), *join = blk_new(0, NULL);
  Blk *elseb = s->els ? blk_new(0, NULL) : join;
  brif(c, thenb, elseb);
  blk_start(thenb);
  gen_stmt(s->then);
  br_open(join);
  if (s->els) {
    blk_start(elseb);
    gen_stmt(s->els);
    br_open(join);
  }
  blk_start(join);
  if (s->init) scope_pop();
}

static void push_loop(Blk *brk, Blk *cont, const char *label) {
  if (F.nloops == 64) hk_error(F.loc, "loops are nested too deeply");
  F.loops[F.nloops++] = (Loop){brk, cont, F.ndefers, label};
}

static void gen_for(Stmt *s) {
  scope_push();
  if (s->init) gen_stmt(s->init);
  Blk *head = blk_new(0, NULL), *body = blk_new(0, NULL), *post = blk_new(0, NULL), *end = blk_new(0, NULL);
  br(head, NULL, 0);
  blk_start(head);
  set_loc(s->loc);
  if (s->e) brif(cond_reg(s->e), body, end);
  else br(body, NULL, 0);
  blk_start(body);
  push_loop(end, post, s->label);
  gen_stmt(s->then);
  F.nloops--;
  br_open(post);
  blk_start(post);
  if (s->post) gen_stmt(s->post);
  br_open(head);
  blk_start(end);
  scope_pop();
}

/* Iteration over a numeric range or the elements of an array or slice. */
static void gen_range(Stmt *s) {
  scope_push();
  Blk *head = blk_new(0, NULL), *body = blk_new(0, NULL), *post = blk_new(0, NULL), *end = blk_new(0, NULL);
  Local *cnt, *lim = NULL;
  Type *ct;
  rch_val base = 0;
  Type *elem = NULL;
  bool is_slice = false;
  if (s->op) {
    Val lo = gen_expr(s->e), hi = gen_expr(s->rhs);
    unify(&lo, &hi, s->loc, "range");
    lo = settle(lo, s->loc);
    hi = settle(hi, s->loc);
    if (lo.ty != hi.ty || lo.ty->k != TY_INT) hk_error(s->loc, "a range needs two integers of the same type, not %s and %s", type_str(lo.ty), type_str(hi.ty));
    ct = lo.ty;
    cnt = add_local(s->loc, ".i", ct);
    cnt->slot = new_slot(ct);
    lim = add_local(s->loc, ".n", ct);
    lim->slot = new_slot(ct);
    store_scalar(ct, rch_v1_slotaddr(B(), cnt->slot), reg_of(lo, s->loc));
    store_scalar(ct, rch_v1_slotaddr(B(), lim->slot), reg_of(hi, s->loc));
  } else {
    ct = ty_i64;
    Val c = gen_expr(s->e);
    if (c.k != V_MEM || (c.ty->k != TY_ARRAY && c.ty->k != TY_SLICE)) hk_error(s->e->loc, "cannot iterate over %s", type_str(c.ty));
    elem = complete(c.ty->elem);
    is_slice = c.ty->k == TY_SLICE;
    cnt = add_local(s->loc, ".i", ct);
    cnt->slot = new_slot(ct);
    lim = add_local(s->loc, ".n", ct);
    lim->slot = new_slot(ct);
    Local *bp = add_local(s->loc, ".p", ty_i64);
    bp->slot = new_slot(ty_i64);
    store_scalar(ct, rch_v1_slotaddr(B(), cnt->slot), iconst(RCH_I64, 0));
    if (is_slice) {
      store_scalar(ty_i64, rch_v1_slotaddr(B(), lim->slot), load_scalar(ty_i64, ptr_off(c.v, 8)));
      store_scalar(type_ptr(elem), rch_v1_slotaddr(B(), bp->slot), load_scalar(type_ptr(elem), c.v));
    } else {
      store_scalar(ty_i64, rch_v1_slotaddr(B(), lim->slot), iconst(RCH_I64, c.ty->len));
      store_scalar(type_ptr(elem), rch_v1_slotaddr(B(), bp->slot), c.v);
    }
    base = 0;
  }
  (void)base;
  br(head, NULL, 0);
  blk_start(head);
  set_loc(s->loc);
  rch_val cv = load_scalar(ct, rch_v1_slotaddr(B(), cnt->slot));
  rch_val lv = load_scalar(ct, rch_v1_slotaddr(B(), lim->slot));
  bool sgn = ct->sign;
  rch_op lt = sgn ? RCH_OP_SLT : RCH_OP_ULT, le = sgn ? RCH_OP_SLE : RCH_OP_ULE;
  rch_val ok = rch_v1_binop(B(), s->op == T_DOTDOTEQ ? le : lt, type_ir(ct), cv, lv);
  brif(ok, body, end);
  blk_start(body);
  push_loop(end, post, s->label);
  scope_push();
  rch_val cur_i = load_scalar(ct, rch_v1_slotaddr(B(), cnt->slot));
  if (s->op || !s->name2) {
    Local *v = add_local(s->loc, s->name, ct);
    if (!s->op) { /* single name over a collection binds the element */
      v->ty = elem;
      v->slot = new_slot(elem);
      Local *bp = find_local(".p");
      rch_val p = load_scalar(type_ptr(elem), rch_v1_slotaddr(B(), bp->slot));
      rch_val off = elem->size == 1 ? cur_i : rch_v1_binop(B(), RCH_OP_MUL, RCH_I64, cur_i, iconst(RCH_I64, elem->size));
      rch_val ea = rch_v1_ptradd(B(), p, off);
      store_val(elem, rch_v1_slotaddr(B(), v->slot), load_from(elem, ea), s->loc);
    } else {
      v->slot = new_slot(ct);
      store_scalar(ct, rch_v1_slotaddr(B(), v->slot), cur_i);
    }
  } else {
    Local *iv = add_local(s->loc, s->name, ty_i64);
    iv->slot = new_slot(ty_i64);
    store_scalar(ty_i64, rch_v1_slotaddr(B(), iv->slot), cur_i);
    Local *v = add_local(s->loc, s->name2, elem);
    v->slot = new_slot(elem);
    Local *bp = find_local(".p");
    rch_val p = load_scalar(type_ptr(elem), rch_v1_slotaddr(B(), bp->slot));
    rch_val off = elem->size == 1 ? cur_i : rch_v1_binop(B(), RCH_OP_MUL, RCH_I64, cur_i, iconst(RCH_I64, elem->size));
    rch_val ea = rch_v1_ptradd(B(), p, off);
    store_val(elem, rch_v1_slotaddr(B(), v->slot), load_from(elem, ea), s->loc);
  }
  gen_stmt(s->then);
  scope_pop();
  F.nloops--;
  br_open(post);
  blk_start(post);
  rch_val c2 = load_scalar(ct, rch_v1_slotaddr(B(), cnt->slot));
  if (s->op == T_DOTDOTEQ) { /* stop at the last value instead of stepping past it */
    rch_val l2 = load_scalar(ct, rch_v1_slotaddr(B(), lim->slot));
    Blk *step = blk_new(0, NULL);
    brif(rch_v1_binop(B(), RCH_OP_EQ, type_ir(ct), c2, l2), end, step);
    blk_start(step);
    c2 = load_scalar(ct, rch_v1_slotaddr(B(), cnt->slot));
  }
  store_scalar(ct, rch_v1_slotaddr(B(), cnt->slot), rch_v1_binop(B(), RCH_OP_ADD, type_ir(ct), c2, iconst(type_ir(ct), 1)));
  br_open(head);
  blk_start(end);
  scope_pop();
}

static void gen_jump(Stmt *s) {
  bool is_break = s->k == S_BREAK;
  for (int i = F.nloops - 1; i >= 0; i--) {
    Loop *l = &F.loops[i];
    if (s->label) {
      if (!l->label || strcmp(l->label, s->label)) continue;
      if (!is_break && !l->cont) hk_error(s->loc, "'continue %s' needs a loop, but '%s' labels a switch", s->label, s->label);
    } else if (!is_break && !l->cont) continue; /* continue skips enclosing switches */
    emit_defers(l->defer_mark);
    br(is_break ? l->brk : l->cont, NULL, 0);
    return;
  }
  if (s->label) hk_error(s->loc, "no enclosing loop or switch is labelled '%s'", s->label);
  hk_error(s->loc, "'%s' outside of a loop%s", is_break ? "break" : "continue", is_break ? " or switch" : "");
}

static void gen_return(Stmt *s) {
  if (F.ret == ty_void) {
    if (s->e) hk_error(s->e->loc, "unexpected return value in a function without a result");
    emit_defers(0);
    rch_builder *b = B();
    rch_v1_ret(b, F.main_void ? rch_v1_iconst(b, RCH_I32, 0) : RCH_NOVAL);
    F.term = true;
    return;
  }
  if (!s->e) hk_error(s->loc, "missing return value");
  Val v = coerce(gen_expr_hint(s->e, F.ret), F.ret, s->e->loc, "return");
  if (type_is_aggregate(F.ret)) {
    copy_mem(load_scalar(type_ptr(F.ret), rch_v1_slotaddr(B(), F.sret_slot)), v.v, F.ret->size);
    emit_defers(0);
    rch_v1_ret(B(), RCH_NOVAL);
  } else {
    rch_val r = reg_of(v, s->e->loc);
    emit_defers(0);
    rch_v1_ret(B(), r);
  }
  F.term = true;
}

static void gen_switch(Stmt *s) {
  Blk *end = blk_new(0, NULL);
  int nc = s->cases.n;
  Blk **bodies = xmalloc(sizeof(Blk *) * (size_t)(nc + 1));
  for (int i = 0; i < nc; i++) bodies[i] = blk_new(0, NULL);
  int dflt = -1;
  for (int i = 0; i < nc; i++)
    if (s->cases.p[i].is_default) {
      if (dflt >= 0) hk_error(s->cases.p[i].loc, "duplicate default case");
      dflt = i;
    }
  Blk *dblk = dflt >= 0 ? bodies[dflt] : end;
  if (s->e) {
    Val tv = settle(gen_expr(s->e), s->e->loc);
    if (tv.ty->k != TY_INT && tv.ty->k != TY_BOOL) hk_error(s->e->loc, "cannot switch on %s", type_str(tv.ty));
    rch_val tag = reg_of(tv, s->e->loc);
    uint64_t vals[512];
    Blk *tgts[512];
    int n = 0;
    for (int i = 0; i < nc; i++) {
      for (int j = 0; j < s->cases.p[i].values.n; j++) {
        Expr *ve = s->cases.p[i].values.p[j];
        Val cv = coerce(gen_expr(ve), tv.ty, ve->loc, "case");
        if (cv.k != V_CONST) hk_error(ve->loc, "case values must be constants");
        for (int k = 0; k < n; k++)
          if (vals[k] == (uint64_t)cv.c.i) hk_error(ve->loc, "duplicate case value %lld", (long long)cv.c.i);
        if (n == 512) hk_error(ve->loc, "too many case values");
        vals[n] = (uint64_t)cv.c.i;
        tgts[n++] = bodies[i];
      }
    }
    rch_block *ib[512];
    const rch_val *ca[512];
    size_t nca[512];
    for (int k = 0; k < n; k++) { ib[k] = tgts[k]->b; ca[k] = NULL; nca[k] = 0; tgts[k]->refs++; }
    dblk->refs++;
    rch_builder *b = B();
    rch_v1_switch(b, type_ir(tv.ty), tag, dblk->b, NULL, 0, (size_t)n, vals, ib, ca, nca);
    F.term = true;
  } else { /* tagless: a chain of boolean tests */
    for (int i = 0; i < nc; i++) {
      for (int j = 0; j < s->cases.p[i].values.n; j++) {
        Expr *ve = s->cases.p[i].values.p[j];
        Blk *next = blk_new(0, NULL);
        brif(cond_reg(ve), bodies[i], next);
        blk_start(next);
      }
    }
    br(dblk, NULL, 0);
  }
  push_loop(end, NULL, s->label);
  for (int i = 0; i < nc; i++) {
    blk_start(bodies[i]);
    scope_push();
    gen_block_stmts(&s->cases.p[i].body);
    scope_pop();
    br_open(end);
  }
  F.nloops--;
  blk_start(end);
}

static void gen_stmt(Stmt *s) {
  set_loc(s->loc);
  switch (s->k) {
    case S_EXPR:
      if (s->e->k != E_CALL) hk_error(s->e->loc, "this expression is not used");
      gen_expr(s->e);
      break;
    case S_VAR: gen_var(s); break;
    case S_CONST: gen_const_stmt(s); break;
    case S_ASSIGN: gen_assign(s); break;
    case S_IF: gen_if(s); break;
    case S_FOR: gen_for(s); break;
    case S_RANGE: gen_range(s); break;
    case S_DESTRUCT: gen_destruct(s); break;
    case S_BREAK: case S_CONTINUE: gen_jump(s); break;
    case S_RETURN: gen_return(s); break;
    case S_BLOCK:
      scope_push();
      gen_block_stmts(&s->stmts);
      scope_pop();
      break;
    case S_DEFER:
      if (F.ndefers == F.capdefers) {
        F.capdefers = F.capdefers ? F.capdefers * 2 : 8;
        F.defers = xrealloc(F.defers, sizeof(Expr *) * (size_t)F.capdefers);
      }
      F.defers[F.ndefers++] = s->e;
      break;
    case S_SWITCH: gen_switch(s); break;
  }
}

/* -------------------------------------------------------------- functions */

static void gen_function(Sym *s) {
  Decl *d = s->decl;
  Type *ft = sym_type(s);
  F.f = rch_v1_func_at(M, s->idx);
  F.cur = NULL;
  F.bld = NULL;
  F.term = false;
  F.loc = d->loc;
  F.ret = ft->ret;
  F.sym = s;
  F.nlocals = F.nscopes = F.ndefers = F.nloops = 0;
  F.main_void = CM->root && !strcmp(d->name, "main") && ft->ret == ty_void;
  F.has_sret = type_is_aggregate(ft->ret);
  rch_type pt[64];
  size_t n = 0;
  if (F.has_sret) pt[n++] = RCH_PTR;
  if (ft->nparams >= 62) hk_error(d->loc, "too many parameters");
  for (int i = 0; i < ft->nparams; i++) pt[n++] = type_is_aggregate(ft->params[i]) ? RCH_PTR : type_ir(ft->params[i]);
  Blk *entry = blk_new(n, pt);
  entry->refs = 1;
  blk_start(entry);
  scope_push();
  size_t ai = 0;
  if (F.has_sret) {
    F.sret_slot = rch_v1_func_slot_new(F.f, 8, 8);
    store_scalar(type_ptr(ty_u8), rch_v1_slotaddr(B(), F.sret_slot), rch_v1_block_arg(entry->b, ai++));
  }
  for (int i = 0; i < ft->nparams; i++) {
    Param *p = &d->params.p[i];
    Type *t = ft->params[i];
    Local *l = add_local(p->loc, p->name, t);
    rch_val arg = rch_v1_block_arg(entry->b, ai++);
    if (type_is_aggregate(t)) {
      l->by_ptr = true;
      l->slot = rch_v1_func_slot_new(F.f, 8, 8);
      store_scalar(type_ptr(t), rch_v1_slotaddr(B(), l->slot), arg);
    } else {
      l->slot = new_slot(t);
      store_scalar(t, rch_v1_slotaddr(B(), l->slot), arg);
    }
  }
  if (have_init && CM->root && !strcmp(d->name, "main")) rch_v1_call(B(), init_func_idx, NULL, 0);
  gen_block_stmts(&d->body->stmts);
  if (!F.term) {
    if (F.cur->refs > 0) {
      if (F.ret != ty_void) hk_error(d->body->loc, "function '%s' may reach its end without returning a value", d->name);
      emit_defers(0);
      rch_builder *b = B();
      rch_v1_ret(b, F.main_void ? rch_v1_iconst(b, RCH_I32, 0) : RCH_NOVAL);
    } else {
      rch_v1_unreachable(F.bld);
    }
    F.term = true;
  }
  F.nscopes = 0;
}

/* ---------------------------------------------------------------- program */

static void const_bytes(Type *t, ConstVal c, uint8_t *out) {
  memset(out, 0, 8);
  if (t->k == TY_FLOAT) {
    double v = c.k == CV_FLOAT ? c.f : (double)c.i;
    if (t->bits == 32) { float f = (float)v; memcpy(out, &f, 4); }
    else memcpy(out, &v, 8);
  } else {
    uint64_t v = (uint64_t)c.i;
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(v >> (8 * i));
  }
}

static void create_global(Sym *s) {
  Type *t = sym_type(s);
  Decl *d = s->decl;
  uint32_t g = rch_v1_global_new(M, s->ir_name, (uint64_t)(t->size ? t->size : 1), align_of(t));
  rch_v1_global_set_attrs(M, g, RCH_VIS_DEFAULT, RCH_LINK_EXTERNAL, RCH_DLL_NONE, 0);
  s->idx = g;
  s->has_idx = true;
  if (!d->value) return;
  ConstVal c;
  if (!const_eval(s->mod, d->value, &c) || c.k == CV_NONE || !type_is_scalar(t) || t->k == TY_PTR) {
    /* anything else runs in the generated init function before main */
    if (ninit == capinit) {
      capinit = capinit ? capinit * 2 : 8;
      init_list = xrealloc(init_list, sizeof(Sym *) * (size_t)capinit);
    }
    init_list[ninit++] = s;
    return;
  }
  if (c.k == CV_BOOL ? t->k != TY_BOOL : (t->k != TY_INT && t->k != TY_FLOAT))
    hk_error(d->loc, "cannot initialise %s with this constant", type_str(t));
  if (c.k == CV_INT && t->k == TY_INT && !is_lit_type(c.ty) && c.ty != t) hk_error(d->loc, "cannot initialise %s with a %s", type_str(t), type_str(c.ty));
  if (c.k == CV_INT && t->k == TY_INT && !cv_fits(c, t)) hk_error(d->loc, "constant %lld overflows %s", (long long)c.i, type_str(t));
  if (c.k == CV_FLOAT && t->k == TY_INT) hk_error(d->loc, "cannot initialise an integer with a float");
  uint8_t buf[8];
  const_bytes(t, c, buf);
  rch_v1_global_set_init(M, g, buf, (uint64_t)t->size);
}

static void create_function(Sym *s, Map *externs) {
  Decl *d = s->decl;
  Type *ft = sym_type(s);
  if (d->is_extern) {
    uint32_t *known = map_get(externs, s->ir_name);
    if (known) { s->idx = *known; s->has_idx = true; return; }
  }
  if (d->recv) {
    Type *rt = ft->params[0];
    Type *base = rt->k == TY_PTR ? rt->elem : rt;
    if (base->k != TY_STRUCT || !base->decl || base->mod != s->mod)
      hk_error(d->loc, "a method receiver must be T or *T for a struct type T of this module");
  }
  rch_sig sig;
  bool is_main = s->mod->root && !strcmp(d->name, "main");
  if (is_main) {
    if (ft->ret != ty_void && ft->ret != ty_i32) hk_error(d->loc, "'main' must return nothing or i32");
    if (d->params.n == 0) {
      sig = rch_v1_sig_new(M, RCH_I32, NULL, 0);
    } else {
      if (d->params.n != 2 || ft->params[0] != ty_i32 || ft->params[1] != type_ptr(type_ptr(ty_u8)))
        hk_error(d->loc, "'main' takes either no parameters or (argc: i32, argv: **u8)");
      rch_type mp[2] = {RCH_I32, RCH_PTR};
      sig = rch_v1_sig_new(M, RCH_I32, mp, 2);
    }
  } else {
    sig = ir_sig(ft, d->loc);
  }
  rch_func *f = rch_v1_func_new(M, s->ir_name, sig, RCH_CC_C);
  rch_v1_func_set_attrs(f, RCH_VIS_DEFAULT, d->is_extern ? RCH_LINK_EXTERN_DECL : RCH_LINK_EXTERNAL, RCH_DLL_NONE, 0);
  s->idx = rch_v1_func_index(f);
  s->has_idx = true;
  if (d->is_extern) {
    uint32_t *p = xmalloc(sizeof *p);
    *p = s->idx;
    map_put(externs, s->ir_name, p);
  }
}

static void gen_init_function(void) {
  F.f = rch_v1_func_at(M, init_func_idx);
  F.cur = NULL;
  F.bld = NULL;
  F.term = false;
  F.ret = ty_void;
  F.main_void = false;
  F.has_sret = false;
  F.nlocals = F.nscopes = F.ndefers = F.nloops = 0;
  Blk *entry = blk_new(0, NULL);
  entry->refs = 1;
  blk_start(entry);
  scope_push();
  for (int i = 0; i < ninit; i++) {
    Sym *s = init_list[i];
    CM = s->mod;
    F.loc = s->decl->loc;
    set_loc(F.loc);
    Type *t = sym_type(s);
    Val v = coerce(gen_expr(s->decl->value), t, s->decl->value->loc, "global initialiser");
    store_val(t, rch_v1_globaladdr(B(), rch_v1_sym_global(s->idx)), v, s->decl->loc);
  }
  rch_v1_ret(B(), RCH_NOVAL);
  F.term = true;
  F.nscopes = 0;
}

rch_module *gen_program(ModVec *mods) {
  M = rch_v1_module_new(rch_host_default());
  for (int i = 0; i < mods->n; i++) declare_module(mods->p[i]);
  Map externs = {0};
  for (int i = 0; i < mods->n; i++) {
    Mod *m = mods->p[i];
    for (int j = 0; j < m->u->decls.n; j++) {
      Decl *d = m->u->decls.p[j];
      if (d->k == D_STRUCT) complete(sym_type(lookup_sym(m, d->name)));
      else if (d->k == D_ENUM || d->k == D_TYPE || d->k == D_CONST) sym_type(lookup_sym(m, d->name));
    }
  }
  for (int i = 0; i < mods->n; i++) {
    Mod *m = mods->p[i];
    for (int j = 0; j < m->u->decls.n; j++) {
      Decl *d = m->u->decls.p[j];
      if (d->k == D_FN) create_function(decl_sym(m, d), &externs);
      else if (d->k == D_VAR) create_global(lookup_sym(m, d->name));
    }
  }
  if (ninit) {
    rch_func *f = rch_v1_func_new(M, "hk.init", rch_v1_sig_new(M, RCH_VOID, NULL, 0), RCH_CC_C);
    rch_v1_func_set_attrs(f, RCH_VIS_DEFAULT, RCH_LINK_INTERNAL, RCH_DLL_NONE, 0);
    init_func_idx = rch_v1_func_index(f);
    have_init = true;
  }
  for (int i = 0; i < mods->n; i++) {
    CM = mods->p[i];
    for (int j = 0; j < CM->u->decls.n; j++) {
      Decl *d = CM->u->decls.p[j];
      if (d->k == D_FN && !d->is_extern) gen_function(decl_sym(CM, d));
    }
  }
  if (have_init) gen_init_function();
  return M;
}
