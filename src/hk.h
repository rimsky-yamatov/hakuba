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
  K_CASE, K_DEFAULT, K_AS, K_TRUE, K_FALSE, K_NIL, K_SIZEOF, K_ALIGNOF, K_IN,
  /* punctuation */
  T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_LBRACK, T_RBRACK, T_COMMA,
  T_COLON, T_DOT, T_DOTDOT, T_DOTDOTEQ, T_ELLIPSIS, T_ARROW, T_ASSIGN, T_DEFINE,
  /* operators */
  T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT, T_AMP, T_PIPE, T_CARET,
  T_TILDE, T_BANG, T_SHL, T_SHR, T_ANDAND, T_OROR, T_EQ, T_NE, T_LT, T_LE,
  T_GT, T_GE,
  T_PLUSW, T_MINUSW, T_STARW, /* wrapping:   +%  -%  *% */
  T_PLUSS, T_MINUSS, T_STARS, /* saturating: +|  -|  *| */
  T_ADD_ASSIGN, T_SUB_ASSIGN, T_MUL_ASSIGN, T_DIV_ASSIGN, T_REM_ASSIGN,
  T_AND_ASSIGN, T_OR_ASSIGN, T_XOR_ASSIGN, T_SHL_ASSIGN, T_SHR_ASSIGN,
  T_PLUSW_ASSIGN, T_MINUSW_ASSIGN, T_STARW_ASSIGN, /* +%=  -%=  *%= */
  T_PLUSS_ASSIGN, T_MINUSS_ASSIGN, T_STARS_ASSIGN, /* +|=  -|=  *|= */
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

/* ------------------------------------------------------------------- AST */

typedef struct TypeExpr TypeExpr;
typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct Decl Decl;

typedef struct { TypeExpr **p; int n, cap; } TypeExprVec;
typedef struct { Expr **p; int n, cap; } ExprVec;
typedef struct { Stmt **p; int n, cap; } StmtVec;
typedef struct { Decl **p; int n, cap; } DeclVec;

typedef enum { TE_NAME, TE_PTR, TE_ARRAY, TE_SLICE, TE_FN, TE_TUPLE } TypeExprKind;

struct TypeExpr {
  TypeExprKind k;
  Loc loc;
  const char *mod;  /* TE_NAME: optional module qualifier */
  const char *name; /* TE_NAME */
  TypeExpr *elem;   /* TE_PTR, TE_ARRAY, TE_SLICE */
  Expr *len;        /* TE_ARRAY: constant length expression */
  TypeExprVec params; /* TE_FN parameters; TE_TUPLE elements */
  TypeExpr *ret;      /* TE_FN: NULL = void */
  bool variadic;      /* TE_FN */
};

typedef enum {
  E_INT, E_FLOAT, E_BOOL, E_STR, E_CHAR, E_NIL, E_IDENT, E_UNARY, E_BINARY,
  E_CALL, E_INDEX, E_SLICE, E_FIELD, E_CAST, E_STRUCTLIT, E_ARRAYLIT,
  E_SIZEOF, E_ALIGNOF, E_TUPLE
} ExprKind;

typedef struct { const char *name; Expr *value; Loc loc; } FieldInit;
typedef struct { FieldInit *p; int n, cap; } FieldInitVec;

struct Expr {
  ExprKind k;
  Loc loc;
  Tok op;            /* E_UNARY / E_BINARY: operator token */
  Expr *x, *y, *z;   /* operands; E_INDEX: x[y]; E_SLICE: x[y:z] */
  const char *name;  /* E_IDENT, E_FIELD */
  uint64_t ival;     /* E_INT, E_CHAR, E_BOOL */
  double fval;       /* E_FLOAT */
  char *str;         /* E_STR bytes */
  size_t slen;
  ExprVec args;      /* E_CALL arguments, E_ARRAYLIT / E_TUPLE elements */
  TypeExpr *type;    /* E_CAST target, E_STRUCTLIT / E_ARRAYLIT type, E_SIZEOF */
  FieldInitVec fields; /* E_STRUCTLIT */
};

typedef enum {
  S_EXPR, S_VAR, S_ASSIGN, S_IF, S_FOR, S_BREAK, S_CONTINUE, S_RETURN,
  S_BLOCK, S_DEFER, S_SWITCH, S_CONST, S_RANGE, S_DESTRUCT
} StmtKind;

typedef struct SwitchCase {
  ExprVec values;   /* empty for default */
  bool is_default;
  StmtVec body;
  Loc loc;
} SwitchCase;
typedef struct { SwitchCase *p; int n, cap; } SwitchCaseVec;

struct Stmt {
  StmtKind k;
  Loc loc;
  const char *name;   /* S_VAR / S_CONST; S_RANGE: element (or index) variable */
  const char *name2;  /* S_RANGE: element variable when an index is also bound */
  const char *label;  /* S_FOR / S_RANGE / S_SWITCH: its label; S_BREAK / S_CONTINUE: the label they target */
  TypeExpr *type;     /* S_VAR / S_CONST: optional declared type */
  bool is_let;        /* S_VAR: immutable */
  Expr *e;            /* S_EXPR, S_VAR/S_CONST init, S_RETURN value, S_DEFER call, S_SWITCH tag, S_IF/S_FOR cond, S_ASSIGN lhs */
  Expr *rhs;          /* S_ASSIGN */
  ExprVec lhs;        /* S_DESTRUCT: targets (names for ':=', lvalues for '=') */
  Tok op;             /* S_ASSIGN: T_ASSIGN or an op-assign token */
  Stmt *init, *post;  /* S_FOR */
  Stmt *then, *els;   /* S_IF; S_FOR body in then */
  StmtVec stmts;      /* S_BLOCK */
  SwitchCaseVec cases;
};

typedef struct Param { const char *name; TypeExpr *type; Loc loc; } Param;
typedef struct { Param *p; int n, cap; } ParamVec;
typedef struct Field { const char *name; TypeExpr *type; Loc loc; } Field;
typedef struct { Field *p; int n, cap; } FieldVec;
typedef struct Member { const char *name; Expr *value; Loc loc; } Member;
typedef struct { Member *p; int n, cap; } MemberVec;

typedef enum { D_FN, D_STRUCT, D_ENUM, D_CONST, D_VAR, D_TYPE, D_IMPORT } DeclKind;

struct Decl {
  DeclKind k;
  Loc loc;
  const char *name;
  bool is_extern;
  bool variadic;
  TypeExpr *recv;        /* D_FN: receiver type for methods (params[0] is the receiver) */
  ParamVec params;       /* D_FN */
  TypeExpr *ret;         /* D_FN result (NULL = void); D_ENUM underlying; D_CONST/D_VAR/D_TYPE type */
  Stmt *body;            /* D_FN: block, NULL for extern */
  FieldVec fields;       /* D_STRUCT */
  MemberVec members;     /* D_ENUM */
  Expr *value;           /* D_CONST / D_VAR initialiser */
  const char *path;      /* D_IMPORT */
  const char *alias;     /* D_IMPORT */
  void *sem;             /* filled in by the checker */
};

typedef struct Unit {
  const char *file;
  const char *name;  /* module name: file stem */
  DeclVec decls;
} Unit;

/* Parse one source file into a Unit. `name` is the module name. */
Unit *parse_unit(const char *file, const char *src, const char *name);

/* ----------------------------------------------------------------- types */

typedef enum {
  TY_VOID, TY_BOOL, TY_INT, TY_FLOAT, TY_PTR, TY_ARRAY, TY_SLICE, TY_STRUCT,
  TY_FN, TY_ILIT, TY_FLIT, TY_NIL
} TyKind;

typedef struct Type Type;
typedef struct SField { const char *name; Type *ty; int64_t off; } SField;

struct Type {
  TyKind k;
  int bits;            /* TY_INT / TY_FLOAT */
  bool sign;           /* TY_INT */
  bool is_enum;        /* TY_INT: a distinct enum type */
  Type *elem;          /* TY_PTR / TY_ARRAY / TY_SLICE */
  int64_t len;         /* TY_ARRAY */
  int64_t size, align;
  const char *name;    /* named types: struct / enum */
  SField *fields;      /* TY_STRUCT */
  int nfields;
  Type **params;       /* TY_FN */
  int nparams;
  Type *ret;           /* TY_FN (ty_void if none) */
  bool variadic;       /* TY_FN */
  bool laid_out;       /* TY_STRUCT: layout has been computed */
  Decl *decl;          /* TY_STRUCT: declaration, for lazy layout */
  struct Mod *mod;
  Type *ptr_to, *slice_of; /* intern caches */
};

extern Type *ty_void, *ty_bool, *ty_i8, *ty_i16, *ty_i32, *ty_i64, *ty_u8,
    *ty_u16, *ty_u32, *ty_u64, *ty_f32, *ty_f64, *ty_ilit, *ty_flit, *ty_nil;

void types_init(void);
Type *type_ptr(Type *elem);
Type *type_slice(Type *elem);
Type *type_array(Type *elem, int64_t len);
Type *type_fn(Type **params, int n, Type *ret, bool variadic);
Type *type_struct_new(const char *name, Decl *d, struct Mod *m);
Type *type_tuple(Type **elems, int n);
Type *type_enum_new(const char *name, Type *base);
void type_struct_layout(Type *t, Type **ftypes, const char **fnames, int n);
const char *type_str(Type *t);
bool type_is_int(Type *t);
bool type_is_float(Type *t);
bool type_is_scalar(Type *t);    /* lives in an IR register */
bool type_is_aggregate(Type *t); /* lives in memory: struct, array, slice */
rch_type type_ir(Type *t);       /* IR type of a scalar */
SField *struct_field(Type *t, const char *name);

/* ------------------------------------------------ modules and symbols */

typedef struct MapEnt { const char *k; void *v; } MapEnt;
typedef struct Map { MapEnt *e; int cap, n; } Map;
void *map_get(Map *m, const char *k);
void map_put(Map *m, const char *k, void *v);

typedef struct ConstVal {
  enum { CV_NONE, CV_INT, CV_FLOAT, CV_BOOL, CV_STR } k;
  int64_t i;
  double f;
  const char *str; /* CV_STR: bytes (not owned), length in `i` */
  Type *ty; /* ty_ilit / ty_flit when untyped */
  bool big; /* integer above INT64_MAX (bits held in i) */
} ConstVal;

typedef enum { SYM_FN, SYM_TYPE, SYM_CONST, SYM_GLOBAL, SYM_MODULE } SymKind;

typedef struct Sym {
  SymKind k;
  const char *name;
  Decl *decl;
  struct Mod *mod;       /* owning module (SYM_MODULE: the imported module) */
  Type *ty;              /* type / function type / variable type */
  int state;             /* 0 = new, 1 = resolving, 2 = done */
  ConstVal cv;           /* SYM_CONST */
  Map members;           /* SYM_TYPE of an enum: member name -> Sym (consts) */
  uint32_t idx;          /* SYM_FN: function index; SYM_GLOBAL: global index */
  bool has_idx;
  const char *ir_name;   /* mangled symbol name */
} Sym;

typedef struct Mod {
  const char *name;
  const char *key;       /* unique load key (path or std/<name>) */
  Unit *u;
  Map syms;              /* top-level names */
  Map imports;           /* local import name -> Sym(SYM_MODULE) */
  bool root;
} Mod;

typedef struct ModVec { Mod **p; int n, cap; } ModVec;

/* Compiler options. */
typedef struct Options {
  bool checked;       /* trap on integer overflow */
  bool bounds;        /* bounds-check indexing */
  const char *std_dir; /* directory to read the standard library from instead of the embedded copy */
} Options;
extern Options opts;

/* Standard library sources embedded at build time (std_data.c). */
typedef struct StdSource { const char *name; const char *src; } StdSource;
extern const StdSource std_sources[];

/* Loads `file` and everything it imports; modules come back in dependency order. */
Mod *load_program(const char *file, ModVec *order);
Type *complete(Type *t);
Type *resolve_type(Mod *m, TypeExpr *te);
bool const_eval(Mod *m, Expr *e, ConstVal *out);
bool const_binary(Loc loc, Tok op, ConstVal a, ConstVal b, ConstVal *out);
bool const_unary(Loc loc, Tok op, ConstVal x, ConstVal *out);
bool const_cast(ConstVal x, Type *t, ConstVal *out);
bool cv_fits(ConstVal v, Type *t);
Sym *lookup_sym(Mod *m, const char *name);
Sym *decl_sym(Mod *m, Decl *d);
Type *sym_type(Sym *s);
void declare_module(Mod *m);

/* Lowers every loaded module into one Raicho module. */
rch_module *gen_program(ModVec *mods);

#endif /* HK_H */
