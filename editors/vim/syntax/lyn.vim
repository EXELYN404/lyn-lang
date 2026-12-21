" Lyn syntax for Vim and Neovim.
if exists("b:current_syntax")
  finish
endif

syntax keyword lynKeyword fn let mut struct trait impl const import extern as dyn
syntax keyword lynControl if else while for in match return break continue
syntax keyword lynContract requires ensures invariant old result
syntax keyword lynType int float str bool void List Map Option Result Json Db
syntax keyword lynType HttpServer HttpRequest HttpResponse Request Response cstr ptr Ptr
syntax keyword lynBoolean true false
syntax keyword lynConstant none some ok err null
syntax match lynDecorator /@\(link\|cimport\)\>/

syntax match lynNumber /\<0x[0-9A-Fa-f_]\+\>/
syntax match lynNumber /\<0b[01_]\+\>/
syntax match lynNumber /\<[0-9][0-9_]*\(\.[0-9_]\+\)\?\([eE][+-]\?[0-9_]\+\)\?\>/
syntax match lynOperator /[+\-*/%=!<>&|?.:]\+/

syntax region lynString start=+"+ skip=+\\\\\|\\"+ end=+"+ contains=lynInterpolation,lynEscape
syntax region lynRawString start=+r#*"+ end=+"#*+
syntax match lynInterpolation /{[^}]*}/ contained
syntax match lynEscape /\\[ntr"\\{}0]/ contained

syntax match lynComment /\/\/.*$/
syntax region lynBlockComment start=/\/\*/ end=/\*\//

highlight def link lynKeyword Keyword
highlight def link lynControl Conditional
highlight def link lynContract Keyword
highlight def link lynType Type
highlight def link lynBoolean Boolean
highlight def link lynConstant Constant
highlight def link lynDecorator PreProc
highlight def link lynNumber Number
highlight def link lynOperator Operator
highlight def link lynString String
highlight def link lynRawString String
highlight def link lynInterpolation Special
highlight def link lynEscape SpecialChar
highlight def link lynComment Comment
highlight def link lynBlockComment Comment

let b:current_syntax = "lyn"
