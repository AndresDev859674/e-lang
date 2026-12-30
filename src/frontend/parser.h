#ifndef ESS_PARSER_H
#define ESS_PARSER_H

#include "ast.h"
#include "lexer.h"

#include <stddef.h>

/* Parses a token list into a Program. Returns 1 on success, 0 on error.
 * The Program is owned by the caller; the tokens are not modified/freed. */
int parser_parse(const Token *tokens, size_t count, Program **out_program,
                 char *err, size_t err_size);

/* Same as parser_parse, resolving `use "path";` relative to source_path
 * before falling back to the working directory. */
int parser_parse_file(const Token *tokens, size_t count,
                      const char *source_path, Program **out_program,
                      char *err, size_t err_size);

/* Sets the last-resort search root for `use` paths: a directory under which
 * the bundled modules live (the compiler's own directory for a portable
 * layout, <prefix>/share/e-lang for a prefix install). It lets
 * `use "lib/hash.ess"` resolve no matter which working directory the compiler
 * is started from. Passing NULL disables the tier. Safe to call once before
 * parsing. */
void parser_set_lib_dir(const char *dir);

#endif /* ESS_PARSER_H */
