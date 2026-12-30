#ifndef ESS_LEXER_H
#define ESS_LEXER_H

#include <stddef.h>

typedef enum {
    TOK_EOF = 0,
    TOK_IDENT,
    TOK_INT,
    TOK_STR,
    TOK_FN,
    TOK_LET,
    TOK_RET,
    TOK_ARENA,
    TOK_MOVE,
    TOK_REG,
    TOK_OPBIN,
    TOK_ASM,
    TOK_IF,
    TOK_ELSE,
    TOK_WHILE,
    TOK_SESSION,
    TOK_TEST,
    TOK_ASSERT,
    TOK_ARROW,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LT,
    TOK_GT,
    TOK_COLON,
    TOK_SEMI,
    TOK_COMMA,
    TOK_EQ,
    TOK_EQEQ,
    TOK_NE,
    TOK_LE,
    TOK_GE,
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,
    TOK_PERCENT,
    TOK_AMP,
    TOK_PIPE,
    TOK_CARET,
    TOK_BANG,
    TOK_TILDE,
    TOK_SHL,
    TOK_SHR,
    TOK_AT,
    TOK_DOT
} TokenKind;

typedef struct {
    TokenKind kind;
    char *text;                 /* identifiers (also keywords) */
    long long int_value;        /* TOK_INT */
    unsigned char *str;         /* TOK_STR */
    size_t str_len;             /* TOK_STR */
    int line;
} Token;

typedef struct {
    Token *items;
    size_t count;
} TokenList;

/* Tokenizes the whole source buffer. Returns 1 on success, 0 on error. */
int lexer_tokenize(const char *source, TokenList *out, char *err, size_t err_size);
void lexer_free(TokenList *list);
const char *token_kind_name(TokenKind kind);

#endif /* ESS_LEXER_H */
