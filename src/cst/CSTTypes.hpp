#pragma once
#include <vector>

namespace AOO::CST::internal {
    typedef uint8_t u8;
    typedef uint64_t u64;
    using std::vector;

    enum struct CSTNodeType : u8 {
    //The lower part completely corresponds to `AOO::Lexer::internal::TokenType`.
        //Keywords
        LEAF_KW_MODULE,
        LEAF_KW_IMPORT,
        LEAF_KW_EXPORT,
        LEAF_KW_TYPE,
        LEAF_KW_TRAIT,
        LEAF_KW_ENUM,
        LEAF_KW_IF,
        LEAF_KW_ELSE,
        LEAF_KW_FOR,
        LEAF_KW_BREAK,
        LEAF_KW_CONTINUE,
        LEAF_KW_MATCH,
        LEAF_KW_RETURN,
        LEAF_KW_PUBLIC,
        LEAF_KW_PRIVATE,
        LEAF_KW_SELF,
        LEAF_KW_OP,
        LEAF_KW_VOID,
        LEAF_KW_AUTO,
        LEAF_KW_AS,
        LEAF_KW_VAL,
        LEAF_KW_REF,
        LEAF_KW_IN,
        LEAF_KW_DUP,
        //Operators
        LEAF_OP_PLUS,                    // +
        LEAF_OP_DOUBLE_PLUS,             // ++
        LEAF_OP_PLUS_EQUAL,              // +=
        LEAF_OP_DASH,                    // -
        LEAF_OP_DOUBLE_DASH,             // --
        LEAF_OP_DASH_EQUAL,              // -=
        LEAF_OP_STAR,                    // *
        LEAF_OP_STAR_EQUAL,              // *=
        LEAF_OP_SLASH,                   // /
        LEAF_OP_SLASH_EQUAL,             // /=
        LEAF_OP_PERCENT,                 // %
        LEAF_OP_PERCENT_EQUAL,           // %=
        LEAF_OP_LESS,                    // <
        LEAF_OP_DOUBLE_LESS,             // <<
        LEAF_OP_LESS_EQUAL,              // <=
        LEAF_OP_DOUBLE_LESS_EQUAL,       // <<=
        LEAF_OP_GREATER,                 // >
        LEAF_OP_DOUBLE_GREATER,          // >>
        LEAF_OP_GREATER_EQUAL,           // >=
        LEAF_OP_DOUBLE_GREATER_EQUAL,    // >>=
        LEAF_OP_BAR,                     // |
        LEAF_OP_DOUBLE_BAR,              // ||
        LEAF_OP_BAR_EQUAL,               // |=
        LEAF_OP_AMPERSAND,               // &
        LEAF_OP_DOUBLE_AMPERSAND,        // &&
        LEAF_OP_AMPERSAND_EQUAL,         // &=
        LEAF_OP_CARET,                   // ^
        LEAF_OP_CARET_EQUAL,             // ^=
        LEAF_OP_TILDE,                   // ~
        LEAF_OP_BANG,                    // !
        LEAF_OP_DOUBLE_BANG,             // !!
        LEAF_OP_EQUAL,                   // =
        LEAF_OP_DOUBLE_EQUAL,            // ==
        LEAF_OP_BANG_EQUAL,              // !=
        LEAF_OP_DOUBLE_QUESTION,         // ??
        LEAF_OP_QUESTION_COLON,          // ?:
        LEAF_OP_COLON,                   // :
        LEAF_OP_DOUBLE_COLON,            // ::
        LEAF_OP_EQUAL_GREATER,           // =>
        LEAF_OP_DASH_GREATER,            // ->
        LEAF_OP_PERIOD,                  // .
        LEAF_OP_DOUBLE_PERIOD,           // ..
        LEAF_OP_TRIPLE_PERIOD,           // ...
        //Characters
        LEAF_CH_SEMICOLON,               // ;
        LEAF_CH_COMMA,                   // ,
        LEAF_CH_LEFT_PAREN,              // (
        LEAF_CH_RIGHT_PAREN,             // )
        LEAF_CH_LEFT_BRACE,              // {
        LEAF_CH_RIGHT_BRACE,             // }
        LEAF_CH_LEFT_BRACKET,            // [
        LEAF_CH_RIGHT_BRACKET,           // ]
        //Binary literals
        LT_BINARY_INT,
        LT_BINARY_INT_U8,
        LT_BINARY_INT_U16,
        LT_BINARY_INT_U32,
        LT_BINARY_INT_U64,
        LT_BINARY_INT_I8,
        LT_BINARY_INT_I16,
        LT_BINARY_INT_I32,
        LT_BINARY_INT_I64,

        //Octal literals
        LT_OCTAL_INT,
        LT_OCTAL_INT_U8,
        LT_OCTAL_INT_U16,
        LT_OCTAL_INT_U32,
        LT_OCTAL_INT_U64,
        LT_OCTAL_INT_I8,
        LT_OCTAL_INT_I16,
        LT_OCTAL_INT_I32,
        LT_OCTAL_INT_I64,

        //Decimal literals
        LT_DECIMAL_INT,
        LT_DECIMAL_INT_U8,
        LT_DECIMAL_INT_U16,
        LT_DECIMAL_INT_U32,
        LT_DECIMAL_INT_U64,
        LT_DECIMAL_INT_I8,
        LT_DECIMAL_INT_I16,
        LT_DECIMAL_INT_I32,
        LT_DECIMAL_INT_I64,
        LT_DECIMAL_FLOAT,
        LT_DECIMAL_FLOAT_F32,
        LT_DECIMAL_FLOAT_F64,

        //Hexadecimal literals
        LT_HEX_INT,
        LT_HEX_INT_U8,
        LT_HEX_INT_U16,
        LT_HEX_INT_U32,
        LT_HEX_INT_U64,
        LT_HEX_INT_I8,
        LT_HEX_INT_I16,
        LT_HEX_INT_I32,
        LT_HEX_INT_I64,
        LT_HEX_FLOAT,
        LT_HEX_FLOAT_F32,
        LT_HEX_FLOAT_F64,

        //Other literals
        LT_CHAR,
        LT_STRING,
        LT_IDENTIFIER,
        LT_LABEL,

        //Misc
        MISC_EOF,
        MISC_ERROR
    };

    struct CSTNode {
        u64 parent;

    };
}