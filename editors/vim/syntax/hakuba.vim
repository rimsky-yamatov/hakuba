" Vim syntax file for Hakuba
if exists("b:current_syntax")
  finish
endif

syn keyword hkbKeyword fn var let const struct enum type if else for in break continue return extern import defer switch case default as
syn keyword hkbConstant true false nil
syn keyword hkbOperator sizeof alignof
syn keyword hkbBuiltin len slice trap unreachable sqrt fabs floor ceil trunc round popcount clz ctz bswap
syn keyword hkbType bool i8 i16 i32 i64 u8 u16 u32 u64 isize usize byte f32 f64 void
syn match   hkbNumber "\<\d[0-9_]*\>"
syn match   hkbNumber "\<0[xX][0-9a-fA-F_]\+\>"
syn match   hkbNumber "\<0[bB][01_]\+\>"
syn match   hkbNumber "\<0[oO][0-7_]\+\>"
syn match   hkbFloat  "\<\d[0-9_]*\.\d[0-9_]*\([eE][+-]\?\d\+\)\?\>"
syn match   hkbFloat  "\<\d[0-9_]*[eE][+-]\?\d\+\>"
syn match   hkbEscape contained "\\\([ntr0\\'\"abfve]\|x\x\x\)"
syn region  hkbString start=+"+ skip=+\\\\\|\\"+ end=+"+ contains=hkbEscape
syn region  hkbChar   start=+'+ skip=+\\\\\|\\'+ end=+'+ contains=hkbEscape
syn keyword hkbTodo contained TODO FIXME XXX
syn region  hkbComment start="//" end="$" contains=hkbTodo
syn region  hkbComment start="/\*" end="\*/" contains=hkbTodo

hi def link hkbKeyword  Keyword
hi def link hkbConstant Constant
hi def link hkbOperator Operator
hi def link hkbBuiltin  Function
hi def link hkbType     Type
hi def link hkbNumber   Number
hi def link hkbFloat    Float
hi def link hkbString   String
hi def link hkbChar     Character
hi def link hkbEscape   SpecialChar
hi def link hkbComment  Comment
hi def link hkbTodo     Todo

let b:current_syntax = "hakuba"
