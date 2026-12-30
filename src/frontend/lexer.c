#include "lexer.h"

#include "common.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void lex_error(char *err, size_t err_size, int line, const char *fmt, ...)
{
    va_list ap;
    int written;

    written = snprintf(err, err_size, "line %d: ", line);
    if (written < 0 || (size_t)written >= err_size) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(err + written, err_size - (size_t)written, fmt, ap);
    va_end(ap);
}

static void token_push(TokenList *list, Token token)
{
    list->items = (Token *)ess_realloc(
        list->items, (list->count + 1) * sizeof(*list->items));
    list->items[list->count++] = token;
}

static int is_ident_start(unsigned char c)
{
    return isalpha(c) || c == '_';
}

static int is_ident_part(unsigned char c)
{
    return isalnum(c) || c == '_';
}

int lexer_tokenize(const char *source, TokenList *out, char *err, size_t err_size)
{
    size_t i = 0;
    size_t length = strlen(source);
    int line = 1;

    memset(out, 0, sizeof(*out));
    if (length >= 2 && source[0] == '#' && source[1] == '!') {
        i = 2;
        while (i < length && source[i] != '\n') {
            ++i;
        }
    }

    while (i < length) {
        unsigned char c = (unsigned char)source[i];
        Token token;
        int token_line = line;

        memset(&token, 0, sizeof(token));
        token.line = token_line;

        if (c == '\n') {
            ++line;
            ++i;
            continue;
        }
        if (isspace(c)) {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < length && source[i + 1] == '/') {
            i += 2;
            while (i < length && source[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < length && source[i + 1] == '*') {
            int closed = 0;

            i += 2; /* opening '/' and '*' */
            while (i < length) {
                if (source[i] == '\n') {
                    ++line;
                    ++i;
                } else if (source[i] == '*' && i + 1 < length &&
                           source[i + 1] == '/') {
                    i += 2; /* closing '*' and '/' */
                    closed = 1;
                    break;
                } else {
                    ++i;
                }
            }
            if (!closed) {
                lex_error(err, err_size, token_line, "unterminated block comment");
                lexer_free(out);
                return 0;
            }
            continue;
        }

        if (c == '"') {
            size_t cap = 16;
            size_t n = 0;
            unsigned char *bytes = (unsigned char *)ess_malloc(cap);
            int closed = 0;

            ++i; /* opening quote */
            while (i < length) {
                unsigned char ch = (unsigned char)source[i++];

                if (ch == '"') {
                    closed = 1;
                    break;
                }
                if (ch == '\n') {
                    lex_error(err, err_size, token_line, "unterminated string literal");
                    free(bytes);
                    lexer_free(out);
                    return 0;
                }
                if (ch == '\\') {
                    unsigned char escape;
                    if (i >= length) {
                        lex_error(err, err_size, token_line, "unterminated escape sequence");
                        free(bytes);
                        lexer_free(out);
                        return 0;
                    }
                    escape = (unsigned char)source[i++];
                    switch (escape) {
                    case 'n': ch = '\n'; break;
                    case 'r': ch = '\r'; break;
                    case 't': ch = '\t'; break;
                    case '0': ch = '\0'; break;
                    case '\\': ch = '\\'; break;
                    case '"': ch = '"'; break;
                    default:
                        lex_error(err, err_size, token_line, "unknown escape sequence '\\%c'", escape);
                        free(bytes);
                        lexer_free(out);
                        return 0;
                    }
                }
                if (n + 1 >= cap) {
                    cap *= 2;
                    bytes = (unsigned char *)ess_realloc(bytes, cap);
                }
                bytes[n++] = ch;
            }
            if (!closed) {
                lex_error(err, err_size, token_line, "unterminated string literal");
                free(bytes);
                lexer_free(out);
                return 0;
            }
            bytes[n] = '\0';
            token.kind = TOK_STR;
            token.str = bytes;
            token.str_len = n;
            token_push(out, token);
            continue;
        }

        if (c == '0' && i + 1 < length && (source[i + 1] == 'x' || source[i + 1] == 'X')) {
            long long value = 0;
            size_t digits = i + 2;
            if (digits >= length || !isxdigit((unsigned char)source[digits])) {
                lex_error(err, err_size, token_line, "invalid hex literal");
                lexer_free(out);
                return 0;
            }
            while (digits < length && isxdigit((unsigned char)source[digits])) {
                unsigned char ch = (unsigned char)source[digits];
                int digit = isdigit(ch) ? ch - '0' : (tolower(ch) - 'a' + 10);
                if (value > (LLONG_MAX - digit) / 16) {
                    lex_error(err, err_size, token_line, "integer literal is too large");
                    lexer_free(out);
                    return 0;
                }
                value = value * 16 + digit;
                ++digits;
            }
            i = digits;
            token.kind = TOK_INT;
            token.int_value = value;
            token_push(out, token);
            continue;
        }

        if (c == '0' && i + 1 < length && (source[i + 1] == 'b' || source[i + 1] == 'B')) {
            long long value = 0;
            size_t bits = i + 2;
            int seen = 0;
            while (bits < length &&
                   (source[bits] == '0' || source[bits] == '1' || source[bits] == '_')) {
                if (source[bits] == '_') {
                    ++bits;
                    continue;
                }
                {
                    int digit = source[bits] - '0';
                    if (value > (LLONG_MAX - digit) / 2) {
                        lex_error(err, err_size, token_line, "integer literal is too large");
                        lexer_free(out);
                        return 0;
                    }
                    value = value * 2 + digit;
                    seen = 1;
                }
                ++bits;
            }
            if (!seen) {
                lex_error(err, err_size, token_line, "invalid binary literal");
                lexer_free(out);
                return 0;
            }
            i = bits;
            token.kind = TOK_INT;
            token.int_value = value;
            token_push(out, token);
            continue;
        }

        if (isdigit(c)) {
            long long value = 0;
            while (i < length && isdigit((unsigned char)source[i])) {
                int digit = source[i] - '0';
                if (value > (LLONG_MAX - digit) / 10) {
                    lex_error(err, err_size, token_line, "integer literal is too large");
                    lexer_free(out);
                    return 0;
                }
                value = value * 10 + digit;
                ++i;
            }
            token.kind = TOK_INT;
            token.int_value = value;
            token_push(out, token);
            continue;
        }

        if (is_ident_start(c)) {
            size_t start = i;
            char *text;
            while (i < length && is_ident_part((unsigned char)source[i])) {
                ++i;
            }
            text = ess_strndup(source + start, i - start);
            token.text = text;
            if (strcmp(text, "fn") == 0) {
                token.kind = TOK_FN;
            } else if (strcmp(text, "let") == 0) {
                token.kind = TOK_LET;
            } else if (strcmp(text, "ret") == 0) {
                token.kind = TOK_RET;
            } else if (strcmp(text, "arena") == 0) {
                token.kind = TOK_ARENA;
            } else if (strcmp(text, "move") == 0) {
                token.kind = TOK_MOVE;
            } else if (strcmp(text, "reg") == 0) {
                token.kind = TOK_REG;
            } else if (strcmp(text, "opbin") == 0) {
                token.kind = TOK_OPBIN;
            } else if (strcmp(text, "asm") == 0) {
                token.kind = TOK_ASM;
            } else if (strcmp(text, "if") == 0) {
                token.kind = TOK_IF;
            } else if (strcmp(text, "else") == 0) {
                token.kind = TOK_ELSE;
            } else if (strcmp(text, "while") == 0) {
                token.kind = TOK_WHILE;
            } else if (strcmp(text, "session") == 0) {
                token.kind = TOK_SESSION;
            } else if (strcmp(text, "test") == 0) {
                token.kind = TOK_TEST;
            } else if (strcmp(text, "assert") == 0) {
                token.kind = TOK_ASSERT;
            } else {
                token.kind = TOK_IDENT;
            }
            token_push(out, token);
            continue;
        }

        if (c == '-' && i + 1 < length && source[i + 1] == '>') {
            token.kind = TOK_ARROW;
            i += 2;
            token_push(out, token);
            continue;
        }

        if (i + 1 < length) {
            unsigned char next = (unsigned char)source[i + 1];
            TokenKind pair = TOK_EOF;
            if (c == '=' && next == '=') pair = TOK_EQEQ;
            else if (c == '!' && next == '=') pair = TOK_NE;
            else if (c == '<' && next == '<') pair = TOK_SHL;
            else if (c == '>' && next == '>') pair = TOK_SHR;
            else if (c == '<' && next == '=') pair = TOK_LE;
            else if (c == '>' && next == '=') pair = TOK_GE;
            if (pair != TOK_EOF) {
                token.kind = pair;
                i += 2;
                token_push(out, token);
                continue;
            }
        }

        switch (c) {
        case '{': token.kind = TOK_LBRACE; break;
        case '}': token.kind = TOK_RBRACE; break;
        case '[': token.kind = TOK_LBRACKET; break;
        case ']': token.kind = TOK_RBRACKET; break;
        case '(': token.kind = TOK_LPAREN; break;
        case ')': token.kind = TOK_RPAREN; break;
        case '<': token.kind = TOK_LT; break;
        case '>': token.kind = TOK_GT; break;
        case ':': token.kind = TOK_COLON; break;
        case ';': token.kind = TOK_SEMI; break;
        case ',': token.kind = TOK_COMMA; break;
        case '=': token.kind = TOK_EQ; break;
        case '+': token.kind = TOK_PLUS; break;
        case '-': token.kind = TOK_MINUS; break;
        case '*': token.kind = TOK_STAR; break;
        case '/': token.kind = TOK_SLASH; break;
        case '%': token.kind = TOK_PERCENT; break;
        case '&': token.kind = TOK_AMP; break;
        case '|': token.kind = TOK_PIPE; break;
        case '^': token.kind = TOK_CARET; break;
        case '!': token.kind = TOK_BANG; break;
        case '~': token.kind = TOK_TILDE; break;
        case '@': token.kind = TOK_AT; break;
        case '.': token.kind = TOK_DOT; break;
        default:
            lex_error(err, err_size, token_line, "unexpected character '%c'", c);
            lexer_free(out);
            return 0;
        }
        ++i;
        token_push(out, token);
    }

    {
        Token eof;
        memset(&eof, 0, sizeof(eof));
        eof.kind = TOK_EOF;
        eof.line = line;
        token_push(out, eof);
    }
    return 1;
}

void lexer_free(TokenList *list)
{
    size_t i;
    for (i = 0; i < list->count; ++i) {
        free(list->items[i].text);
        free(list->items[i].str);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
}

const char *token_kind_name(TokenKind kind)
{
    switch (kind) {
    case TOK_EOF: return "end of file";
    case TOK_IDENT: return "identifier";
    case TOK_INT: return "integer literal";
    case TOK_STR: return "string literal";
    case TOK_FN: return "'fn'";
    case TOK_LET: return "'let'";
    case TOK_RET: return "'ret'";
    case TOK_ARENA: return "'arena'";
    case TOK_MOVE: return "'move'";
    case TOK_REG: return "'reg'";
    case TOK_OPBIN: return "'opbin'";
    case TOK_ASM: return "'asm'";
    case TOK_IF: return "'if'";
    case TOK_ELSE: return "'else'";
    case TOK_WHILE: return "'while'";
    case TOK_SESSION: return "'session'";
    case TOK_ARROW: return "'->'";
    case TOK_LBRACE: return "'{'";
    case TOK_RBRACE: return "'}'";
    case TOK_LBRACKET: return "'['";
    case TOK_RBRACKET: return "']'";
    case TOK_LPAREN: return "'('";
    case TOK_RPAREN: return "')'";
    case TOK_LT: return "'<'";
    case TOK_GT: return "'>'";
    case TOK_COLON: return "':'";
    case TOK_SEMI: return "';'";
    case TOK_COMMA: return "','";
    case TOK_EQ: return "'='";
    case TOK_EQEQ: return "'=='";
    case TOK_NE: return "'!='";
    case TOK_LE: return "'<='";
    case TOK_GE: return "'>='";
    case TOK_PLUS: return "'+'";
    case TOK_MINUS: return "'-'";
    case TOK_STAR: return "'*'";
    case TOK_SLASH: return "'/'";
    case TOK_PERCENT: return "'%'";
    case TOK_AMP: return "'&'";
    case TOK_PIPE: return "'|'";
    case TOK_CARET: return "'^'";
    case TOK_BANG: return "'!'";
    case TOK_TILDE: return "'~'";
    case TOK_SHL: return "'<<'";
    case TOK_SHR: return "'>>'";
    case TOK_AT: return "'@'";
    case TOK_DOT: return "'.'";
    default: return "token";
    }
}
