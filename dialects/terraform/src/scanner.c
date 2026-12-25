#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "tree_sitter/parser.h"

enum TokenType {
    QUOTED_TEMPLATE_START,
    QUOTED_TEMPLATE_END,
    TEMPLATE_LITERAL_CHUNK,
    TEMPLATE_INTERPOLATION_START,
    TEMPLATE_INTERPOLATION_END,
    TEMPLATE_DIRECTIVE_START,
    TEMPLATE_DIRECTIVE_END,
    HEREDOC_IDENTIFIER,
};

/*
 * The context stack is kept in its serialized form, so it can never outgrow the serialization buffer: a push that does
 * not fit is refused, which gives a parse error. Each frame ends in its tag byte, so the last byte is the top of the
 * stack. A heredoc frame is [identifier bytes][identifier length, 2 bytes][tag]; the others are only the tag.
 */
enum {
    QUOTED = 1,
    INTERPOLATION = 2,
    DIRECTIVE = 3,
    HEREDOC = 4,
    TYPE_MASK = 7,
    /* The newline that ends the heredoc opener has not been skipped yet. */
    OPENER_NEWLINE = 8,
    /* The line that starts here is the closing identifier. */
    TERMINATOR_NEXT = 16,
};

#define CAPACITY TREE_SITTER_SERIALIZATION_BUFFER_SIZE
/* Length (2 bytes) and tag. */
#define HEREDOC_OVERHEAD 3
#define MAX_IDENTIFIER (CAPACITY - HEREDOC_OVERHEAD)

typedef struct {
    uint16_t length;
    uint8_t data[CAPACITY];
} Scanner;

static inline void advance(TSLexer *lexer) { lexer->advance(lexer, false); }

static inline void skip(TSLexer *lexer) { lexer->advance(lexer, true); }

static inline bool emit(TSLexer *lexer, enum TokenType token) {
    lexer->result_symbol = token;
    return true;
}

static inline uint8_t top(const Scanner *scanner) { return scanner->length ? scanner->data[scanner->length - 1] : 0; }

static inline uint8_t top_type(const Scanner *scanner) { return top(scanner) & TYPE_MASK; }

static inline unsigned identifier_length(const Scanner *scanner) {
    return scanner->data[scanner->length - 3] | ((unsigned)scanner->data[scanner->length - 2] << 8);
}

static bool push(Scanner *scanner, uint8_t tag) {
    if (scanner->length >= CAPACITY) {
        return false;
    }
    scanner->data[scanner->length++] = tag;
    return true;
}

static void pop(Scanner *scanner) {
    unsigned size = 1;
    if (top_type(scanner) == HEREDOC && scanner->length >= HEREDOC_OVERHEAD) {
        size = HEREDOC_OVERHEAD + identifier_length(scanner);
    }
    scanner->length = size < scanner->length ? (uint16_t)(scanner->length - size) : 0;
}

static bool is_identifier_char(int32_t c) {
    if (c >= 0x80) {
        /* Locale independent: any non-ASCII character that is not a space. */
        return c != 0xFEFF && !iswspace((wint_t)c);
    }
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static unsigned encode_utf8(int32_t c, uint8_t *out) {
    if (c < 0x80) {
        out[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (uint8_t)(0xC0 | (c >> 6));
        out[1] = (uint8_t)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (uint8_t)(0xE0 | (c >> 12));
        out[1] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (uint8_t)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (uint8_t)(0xF0 | ((c >> 18) & 0x07));
    out[1] = (uint8_t)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (uint8_t)(0x80 | (c & 0x3F));
    return 4;
}

static void skip_line_space(TSLexer *lexer, bool is_padding) {
    while (!lexer->eof(lexer) && lexer->lookahead != '\n' && iswspace((wint_t)lexer->lookahead)) {
        lexer->advance(lexer, is_padding);
    }
}

/* Consumes the identifier of the heredoc on top of the stack. */
static bool match_identifier(const Scanner *scanner, TSLexer *lexer) {
    unsigned length = identifier_length(scanner);
    const uint8_t *identifier = &scanner->data[scanner->length - HEREDOC_OVERHEAD - length];
    unsigned matched = 0;
    while (matched < length) {
        uint8_t bytes[4];
        if (lexer->eof(lexer) || !is_identifier_char(lexer->lookahead)) {
            return false;
        }
        unsigned size = encode_utf8(lexer->lookahead, bytes);
        if (size > length - matched || memcmp(bytes, identifier + matched, size) != 0) {
            return false;
        }
        matched += size;
        advance(lexer);
    }
    return true;
}

/*
 * Looks past the end of the current token, at the start of a line, for the closing identifier alone on that line, and
 * records the answer in the heredoc frame. The caller has already called mark_end.
 */
static void peek_terminator(Scanner *scanner, TSLexer *lexer) {
    skip_line_space(lexer, false);
    if (!match_identifier(scanner, lexer)) {
        return;
    }
    skip_line_space(lexer, false);
    if (lexer->eof(lexer) || lexer->lookahead == '\n') {
        scanner->data[scanner->length - 1] |= TERMINATOR_NEXT;
    }
}

static bool scan_heredoc_opener(Scanner *scanner, TSLexer *lexer) {
    uint8_t identifier[MAX_IDENTIFIER];
    unsigned length = 0;
    while (!lexer->eof(lexer) && is_identifier_char(lexer->lookahead)) {
        uint8_t bytes[4];
        unsigned size = encode_utf8(lexer->lookahead, bytes);
        if (size > MAX_IDENTIFIER - length) {
            return false;
        }
        memcpy(identifier + length, bytes, size);
        length += size;
        advance(lexer);
    }
    lexer->mark_end(lexer);
    if (lexer->lookahead == '\r') {
        advance(lexer);
    }
    if (length == 0 || lexer->lookahead != '\n' || length + HEREDOC_OVERHEAD > CAPACITY - (unsigned)scanner->length) {
        return false;
    }
    advance(lexer);
    memcpy(&scanner->data[scanner->length], identifier, length);
    scanner->length += (uint16_t)length;
    scanner->data[scanner->length++] = (uint8_t)(length & 0xFF);
    scanner->data[scanner->length++] = (uint8_t)(length >> 8);
    scanner->data[scanner->length++] = HEREDOC | OPENER_NEWLINE;
    peek_terminator(scanner, lexer);
    return emit(lexer, HEREDOC_IDENTIFIER);
}

static bool scan_escape(TSLexer *lexer) {
    advance(lexer);
    int digits = 0;
    switch (lexer->lookahead) {
        case '"':
        case 'n':
        case 'r':
        case 't':
        case '\\':
            break;
        case 'u':
            digits = 4;
            break;
        case 'U':
            digits = 8;
            break;
        default:
            return false;
    }
    advance(lexer);
    for (int i = 0; i < digits; i++) {
        if (!iswxdigit((wint_t)lexer->lookahead)) {
            return false;
        }
        advance(lexer);
    }
    return emit(lexer, TEMPLATE_LITERAL_CHUNK);
}

/* `${` and `%{` open a nested context; `$${` and `%%{` are literal; a lone `$` or `%` is literal. */
static bool scan_sigil(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {
    int32_t sigil = lexer->lookahead;
    bool is_interpolation = sigil == '$';
    enum TokenType start = is_interpolation ? TEMPLATE_INTERPOLATION_START : TEMPLATE_DIRECTIVE_START;
    advance(lexer);
    lexer->mark_end(lexer);
    if (lexer->lookahead == '{' && valid_symbols[start]) {
        if (!push(scanner, is_interpolation ? INTERPOLATION : DIRECTIVE)) {
            return false;
        }
        advance(lexer);
        lexer->mark_end(lexer);
        return emit(lexer, start);
    }
    if (lexer->lookahead == sigil) {
        advance(lexer);
        if (lexer->lookahead == '{') {
            advance(lexer);
            lexer->mark_end(lexer);
        }
    }
    return emit(lexer, TEMPLATE_LITERAL_CHUNK);
}

static bool scan_template(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {
    bool is_heredoc = top_type(scanner) == HEREDOC;

    if (is_heredoc && (top(scanner) & OPENER_NEWLINE)) {
        if (lexer->lookahead == '\r') {
            skip(lexer);
        }
        if (lexer->lookahead == '\n') {
            skip(lexer);
        }
        scanner->data[scanner->length - 1] &= (uint8_t)~OPENER_NEWLINE;
    }

    if (is_heredoc && (top(scanner) & TERMINATOR_NEXT)) {
        skip_line_space(lexer, true);
        if (!valid_symbols[HEREDOC_IDENTIFIER] || !match_identifier(scanner, lexer)) {
            return false;
        }
        pop(scanner);
        return emit(lexer, HEREDOC_IDENTIFIER);
    }

    if (lexer->eof(lexer)) {
        return false;
    }

    int32_t c = lexer->lookahead;
    if (!is_heredoc && c == '"') {
        if (!valid_symbols[QUOTED_TEMPLATE_END]) {
            return false;
        }
        pop(scanner);
        advance(lexer);
        return emit(lexer, QUOTED_TEMPLATE_END);
    }

    if (!valid_symbols[TEMPLATE_LITERAL_CHUNK]) {
        return false;
    }
    if (c == '$' || c == '%') {
        return scan_sigil(scanner, lexer, valid_symbols);
    }
    if (!is_heredoc && c == '\\') {
        return scan_escape(lexer);
    }
    if (is_heredoc && c == '\n') {
        advance(lexer);
        lexer->mark_end(lexer);
        peek_terminator(scanner, lexer);
        return emit(lexer, TEMPLATE_LITERAL_CHUNK);
    }

    /* A run of ordinary characters is one chunk, so long templates make few tokens. */
    do {
        advance(lexer);
        c = lexer->lookahead;
    } while (!lexer->eof(lexer) && c != '$' && c != '%' && (is_heredoc ? c != '\n' : c != '"' && c != '\\'));
    return emit(lexer, TEMPLATE_LITERAL_CHUNK);
}

static bool scan(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {
    uint8_t type = top_type(scanner);

    /* Whitespace is content inside a template, and is only skipped outside one. */
    if (type == QUOTED || type == HEREDOC) {
        return scan_template(scanner, lexer, valid_symbols);
    }

    while (iswspace((wint_t)lexer->lookahead)) {
        skip(lexer);
    }

    if (valid_symbols[QUOTED_TEMPLATE_START] && lexer->lookahead == '"') {
        if (!push(scanner, QUOTED)) {
            return false;
        }
        advance(lexer);
        return emit(lexer, QUOTED_TEMPLATE_START);
    }
    if (lexer->lookahead == '}') {
        enum TokenType end = type == INTERPOLATION ? TEMPLATE_INTERPOLATION_END : TEMPLATE_DIRECTIVE_END;
        if ((type == INTERPOLATION || type == DIRECTIVE) && valid_symbols[end]) {
            pop(scanner);
            advance(lexer);
            return emit(lexer, end);
        }
        return false;
    }
    /* A literal chunk is never valid right after `<<`: both are valid only in error recovery, which must not open one. */
    if (valid_symbols[HEREDOC_IDENTIFIER] && !valid_symbols[TEMPLATE_LITERAL_CHUNK]) {
        return scan_heredoc_opener(scanner, lexer);
    }
    return false;
}

void *tree_sitter_terraform_external_scanner_create(void) { return calloc(1, sizeof(Scanner)); }

void tree_sitter_terraform_external_scanner_destroy(void *payload) { free(payload); }

unsigned tree_sitter_terraform_external_scanner_serialize(void *payload, char *buffer) {
    Scanner *scanner = (Scanner *)payload;
    if (scanner->length > 0) {
        memcpy(buffer, scanner->data, scanner->length);
    }
    return scanner->length;
}

void tree_sitter_terraform_external_scanner_deserialize(void *payload, const char *buffer, unsigned length) {
    Scanner *scanner = (Scanner *)payload;
    scanner->length = 0;
    if (length > 0 && length <= CAPACITY) {
        memcpy(scanner->data, buffer, length);
        scanner->length = (uint16_t)length;
    }
}

bool tree_sitter_terraform_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {
    return scan((Scanner *)payload, lexer, valid_symbols);
}
