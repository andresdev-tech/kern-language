/*
 * kern — Kern language compiler: .krn → C → native binary
 * Usage: kern program.krn [-o output]
 *
 * Syntax:
 *   var name = "string" | number
 *   get name = "path.csv"
 *   select col1, col2 from name [where cond] [limit n]
 *   show
 *   count
 *   for i row in name { ... }
 *   if (cond) { ... }
 *   print expr
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/wait.h>

#define MAX_TOKENS  8192
#define MAX_COLS    64
#define MAX_CONDS   32
#define MAX_STR     512
#define MAX_STMTS   256

/* ── Token types ── */
enum TokenType {
    TOK_VAR, TOK_GET, TOK_IF, TOK_FOR, TOK_IN, TOK_PRINT, TOK_FROM,
    TOK_SELECT, TOK_WHERE, TOK_SHOW, TOK_LIMIT, TOK_COUNT,
    TOK_AND, TOK_OR,
    TOK_IDENT, TOK_STRING, TOK_NUMBER,
    TOK_COMMA, TOK_STAR, TOK_DOT,
    TOK_ASSIGN,
    TOK_OP_EQ, TOK_OP_NEQ, TOK_OP_GT, TOK_OP_LT, TOK_OP_GTE, TOK_OP_LTE,
    TOK_LBRACE, TOK_RBRACE, TOK_LPAREN, TOK_RPAREN,
    TOK_EOF
};

typedef struct {
    enum TokenType type;
    char sval[MAX_STR];
    double nval;
    int line;
} Token;

/* ── AST ── */
enum StmtType {
    STMT_VAR,
    STMT_GET,
    STMT_IF,
    STMT_FOR,
    STMT_SELECT,
    STMT_SHOW,
    STMT_COUNT,
    STMT_PRINT
};

typedef struct {
    char col[MAX_STR];
    int op;
    int val_is_num;
    int val_is_field;
    char sval[MAX_STR];
    char obj[MAX_STR];
    char field[MAX_STR];
    double nval;
} Condition;

typedef struct Stmt Stmt;
struct Stmt {
    enum StmtType type;
    char name[MAX_STR];
    char name2[MAX_STR];
    char name3[MAX_STR];
    char str_val[MAX_STR];
    double num_val;
    int is_num;

    int select_all;
    int ncols;
    char cols[MAX_COLS][MAX_STR];
    char source[MAX_STR];
    int nconds;
    Condition conds[MAX_CONDS];
    int logic[MAX_CONDS];
    int has_limit;
    int limit_n;

    char print_obj[MAX_STR];
    char print_field[MAX_STR];
    int print_is_string;

    Stmt *body;
    int nbody;
};

/* ── Lexer ── */

static Token tokens[MAX_TOKENS];
static int ntokens;

static void add_token(enum TokenType t, const char *s, double n, int line) {
    Token *tk = &tokens[ntokens++];
    tk->type = t;
    if (s) strncpy(tk->sval, s, MAX_STR - 1);
    else tk->sval[0] = 0;
    tk->nval = n;
    tk->line = line;
}

static int is_keyword(const char *w) {
    if (!strcasecmp(w, "var"))    return TOK_VAR;
    if (!strcasecmp(w, "get"))    return TOK_GET;
    if (!strcasecmp(w, "if"))     return TOK_IF;
    if (!strcasecmp(w, "for"))    return TOK_FOR;
    if (!strcasecmp(w, "in"))     return TOK_IN;
    if (!strcasecmp(w, "print"))  return TOK_PRINT;
    if (!strcasecmp(w, "from"))   return TOK_FROM;
    if (!strcasecmp(w, "LOAD"))   return TOK_GET;
    if (!strcasecmp(w, "SELECT")) return TOK_SELECT;
    if (!strcasecmp(w, "WHERE"))  return TOK_WHERE;
    if (!strcasecmp(w, "SHOW"))   return TOK_SHOW;
    if (!strcasecmp(w, "LIMIT"))  return TOK_LIMIT;
    if (!strcasecmp(w, "COUNT"))  return TOK_COUNT;
    if (!strcasecmp(w, "AND"))    return TOK_AND;
    if (!strcasecmp(w, "OR"))     return TOK_OR;
    if (!strcasecmp(w, "select")) return TOK_SELECT;
    if (!strcasecmp(w, "where"))  return TOK_WHERE;
    if (!strcasecmp(w, "show"))   return TOK_SHOW;
    if (!strcasecmp(w, "limit"))  return TOK_LIMIT;
    if (!strcasecmp(w, "count"))  return TOK_COUNT;
    return -1;
}

static void tokenize(const char *src) {
    ntokens = 0;
    int i = 0, len = strlen(src), line = 1;
    while (i < len) {
        if (src[i] == '\n') { line++; i++; continue; }
        if (src[i] == ' ' || src[i] == '\t' || src[i] == '\r') { i++; continue; }
        if (src[i] == '/' && i+1 < len && src[i+1] == '/') {
            while (i < len && src[i] != '\n') i++;
            continue;
        }
        if (src[i] == '{') { add_token(TOK_LBRACE, "{", 0, line); i++; continue; }
        if (src[i] == '}') { add_token(TOK_RBRACE, "}", 0, line); i++; continue; }
        if (src[i] == '(') { add_token(TOK_LPAREN, "(", 0, line); i++; continue; }
        if (src[i] == ')') { add_token(TOK_RPAREN, ")", 0, line); i++; continue; }
        if (src[i] == '.') { add_token(TOK_DOT, ".", 0, line); i++; continue; }
        if (src[i] == ',') { add_token(TOK_COMMA, ",", 0, line); i++; continue; }
        if (src[i] == '*') { add_token(TOK_STAR, "*", 0, line); i++; continue; }
        if (src[i] == '"') {
            i++;
            int start = i;
            while (i < len && src[i] != '"') i++;
            char buf[MAX_STR] = {0};
            int n = i - start;
            if (n >= MAX_STR) n = MAX_STR - 1;
            memcpy(buf, src + start, n);
            add_token(TOK_STRING, buf, 0, line);
            i++;
            continue;
        }
        if (src[i] == '!' && i+1 < len && src[i+1] == '=') {
            add_token(TOK_OP_NEQ, "!=", 0, line); i += 2; continue;
        }
        if (src[i] == '=' && i+1 < len && src[i+1] == '=') {
            add_token(TOK_OP_EQ, "==", 0, line); i += 2; continue;
        }
        if (src[i] == '>' && i+1 < len && src[i+1] == '=') {
            add_token(TOK_OP_GTE, ">=", 0, line); i += 2; continue;
        }
        if (src[i] == '<' && i+1 < len && src[i+1] == '=') {
            add_token(TOK_OP_LTE, "<=", 0, line); i += 2; continue;
        }
        if (src[i] == '=') { add_token(TOK_ASSIGN, "=", 0, line); i++; continue; }
        if (src[i] == '>') { add_token(TOK_OP_GT, ">", 0, line); i++; continue; }
        if (src[i] == '<') { add_token(TOK_OP_LT, "<", 0, line); i++; continue; }
        if (isdigit(src[i]) || (src[i] == '-' && i+1 < len && isdigit(src[i+1]))) {
            char buf[64] = {0};
            int j = 0;
            if (src[i] == '-') buf[j++] = src[i++];
            while (i < len && (isdigit(src[i]) || src[i] == '.'))
                buf[j++] = src[i++];
            add_token(TOK_NUMBER, buf, atof(buf), line);
            continue;
        }
        if (isalpha(src[i]) || src[i] == '_') {
            char buf[MAX_STR] = {0};
            int j = 0;
            while (i < len && (isalnum(src[i]) || src[i] == '_'))
                buf[j++] = src[i++];
            int kw = is_keyword(buf);
            if (kw >= 0) add_token(kw, buf, 0, line);
            else add_token(TOK_IDENT, buf, 0, line);
            continue;
        }
        fprintf(stderr, "kern:%d: unexpected character '%c'\n", line, src[i]);
        exit(1);
    }
    add_token(TOK_EOF, NULL, 0, line);
}

/* ── Parser ── */

static int pos;
static Token *peek(void) { return &tokens[pos]; }
static Token *eat(void)  { return &tokens[pos++]; }

static void expect(enum TokenType t) {
    if (peek()->type != t) {
        fprintf(stderr, "kern:%d: unexpected token '%s'\n", peek()->line, peek()->sval);
        exit(1);
    }
}

static void parse_condition(Condition *c) {
    expect(TOK_IDENT);
    char *first = eat()->sval;
    if (peek()->type == TOK_DOT) {
        eat();
        expect(TOK_IDENT);
        snprintf(c->col, MAX_STR, "%s", eat()->sval);
        strcpy(c->obj, first);
    } else {
        strcpy(c->col, first);
        c->obj[0] = 0;
    }
    c->op = eat()->type;
    if (peek()->type == TOK_STRING) {
        c->val_is_num = 0;
        c->val_is_field = 0;
        strcpy(c->sval, eat()->sval);
    } else if (peek()->type == TOK_NUMBER) {
        c->val_is_num = 1;
        c->val_is_field = 0;
        c->nval = eat()->nval;
    } else if (peek()->type == TOK_IDENT) {
        char *v = eat()->sval;
        if (peek()->type == TOK_DOT) {
            eat();
            expect(TOK_IDENT);
            c->val_is_field = 1;
            strcpy(c->obj, v);
            strcpy(c->field, eat()->sval);
        } else {
            c->val_is_num = 0;
            c->val_is_field = 0;
            strcpy(c->sval, v);
        }
    }
}

static Stmt *parse_stmts(int *count);

static Stmt parse_stmt(void) {
    Stmt s;
    memset(&s, 0, sizeof(s));

    if (peek()->type == TOK_VAR) {
        eat();
        s.type = STMT_VAR;
        expect(TOK_IDENT);
        strcpy(s.name, eat()->sval);
        expect(TOK_ASSIGN);
        eat();
        if (peek()->type == TOK_STRING) {
            s.is_num = 0;
            strcpy(s.str_val, eat()->sval);
        } else if (peek()->type == TOK_NUMBER) {
            s.is_num = 1;
            s.num_val = eat()->nval;
        } else {
            fprintf(stderr, "kern:%d: expected string or number after '='\n", peek()->line);
            exit(1);
        }
    } else if (peek()->type == TOK_GET) {
        eat();
        s.type = STMT_GET;
        if (peek()->type == TOK_STRING) {
            strcpy(s.name, "_default");
            strcpy(s.str_val, eat()->sval);
        } else {
            expect(TOK_IDENT);
            strcpy(s.name, eat()->sval);
            expect(TOK_ASSIGN);
            eat();
            expect(TOK_STRING);
            strcpy(s.str_val, eat()->sval);
        }
    } else if (peek()->type == TOK_IF) {
        eat();
        s.type = STMT_IF;
        expect(TOK_LPAREN);
        eat();
        s.nconds = 0;
        parse_condition(&s.conds[s.nconds++]);
        while (peek()->type == TOK_AND || peek()->type == TOK_OR) {
            s.logic[s.nconds - 1] = eat()->type;
            parse_condition(&s.conds[s.nconds++]);
        }
        expect(TOK_RPAREN);
        eat();
        expect(TOK_LBRACE);
        eat();
        s.body = parse_stmts(&s.nbody);
        expect(TOK_RBRACE);
        eat();
    } else if (peek()->type == TOK_FOR) {
        eat();
        s.type = STMT_FOR;
        expect(TOK_IDENT);
        strcpy(s.name, eat()->sval);    /* index var */
        expect(TOK_IDENT);
        strcpy(s.name2, eat()->sval);   /* row var */
        expect(TOK_IN);
        eat();
        expect(TOK_IDENT);
        strcpy(s.name3, eat()->sval);   /* collection */
        expect(TOK_LBRACE);
        eat();
        s.body = parse_stmts(&s.nbody);
        expect(TOK_RBRACE);
        eat();
    } else if (peek()->type == TOK_SELECT) {
        eat();
        s.type = STMT_SELECT;
        if (peek()->type == TOK_STAR) {
            eat();
            s.select_all = 1;
        } else {
            s.select_all = 0;
            s.ncols = 0;
            expect(TOK_IDENT);
            strcpy(s.cols[s.ncols++], eat()->sval);
            while (peek()->type == TOK_COMMA) {
                eat();
                expect(TOK_IDENT);
                strcpy(s.cols[s.ncols++], eat()->sval);
            }
        }
        if (peek()->type == TOK_FROM) {
            eat();
            expect(TOK_IDENT);
            strcpy(s.source, eat()->sval);
        }
        if (peek()->type == TOK_WHERE) {
            eat();
            s.nconds = 0;
            parse_condition(&s.conds[s.nconds++]);
            while (peek()->type == TOK_AND || peek()->type == TOK_OR) {
                s.logic[s.nconds - 1] = eat()->type;
                parse_condition(&s.conds[s.nconds++]);
            }
        }
        if (peek()->type == TOK_LIMIT) {
            eat();
            expect(TOK_NUMBER);
            s.has_limit = 1;
            s.limit_n = (int)eat()->nval;
        }
    } else if (peek()->type == TOK_SHOW) {
        eat();
        s.type = STMT_SHOW;
    } else if (peek()->type == TOK_COUNT) {
        eat();
        s.type = STMT_COUNT;
    } else if (peek()->type == TOK_PRINT) {
        eat();
        s.type = STMT_PRINT;
        if (peek()->type == TOK_STRING) {
            s.print_is_string = 1;
            strcpy(s.str_val, eat()->sval);
        } else {
            expect(TOK_IDENT);
            strcpy(s.print_obj, eat()->sval);
            if (peek()->type == TOK_DOT) {
                eat();
                expect(TOK_IDENT);
                strcpy(s.print_field, eat()->sval);
            }
        }
    } else {
        fprintf(stderr, "kern:%d: unexpected token '%s'\n", peek()->line, peek()->sval);
        exit(1);
    }
    return s;
}

static Stmt *parse_stmts(int *count) {
    Stmt *stmts = calloc(MAX_STMTS, sizeof(Stmt));
    *count = 0;
    while (peek()->type != TOK_EOF && peek()->type != TOK_RBRACE) {
        stmts[(*count)++] = parse_stmt();
    }
    return stmts;
}

/* ── Code generator ── */

static const char *op_str(int op) {
    switch (op) {
        case TOK_OP_EQ:  return "==";
        case TOK_OP_NEQ: return "!=";
        case TOK_OP_GT:  return ">";
        case TOK_OP_LT:  return "<";
        case TOK_OP_GTE: return ">=";
        case TOK_OP_LTE: return "<=";
        case TOK_ASSIGN:  return "==";
    }
    return "==";
}

static int indent_level;
static void ind(FILE *out) {
    for (int i = 0; i < indent_level; i++) fprintf(out, "    ");
}

static int has_any_csv;

static void emit_csv_helpers(FILE *out) {
    fprintf(out,
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n\n"
        "#define MAX_LINE 65536\n"
        "#define MAX_FIELDS 256\n\n"
        "typedef struct {\n"
        "    FILE *fp;\n"
        "    char header_buf[MAX_LINE];\n"
        "    char *hdr[MAX_FIELDS];\n"
        "    int nhdr;\n"
        "    char line[MAX_LINE];\n"
        "    char *fields[MAX_FIELDS];\n"
        "    int nfields;\n"
        "    long row_index;\n"
        "} CsvData;\n\n"
        "static int split_csv(char *line, char **fields, int max) {\n"
        "    int n = 0;\n"
        "    char *p = line;\n"
        "    while (*p && n < max) {\n"
        "        if (*p == '\"') {\n"
        "            p++;\n"
        "            fields[n] = p;\n"
        "            while (*p && !(*p == '\"' && (*(p+1) == ',' || *(p+1) == '\\0' || *(p+1) == '\\n' || *(p+1) == '\\r'))) p++;\n"
        "            if (*p == '\"') *p++ = 0;\n"
        "            if (*p == ',') p++;\n"
        "        } else {\n"
        "            fields[n] = p;\n"
        "            while (*p && *p != ',' && *p != '\\n' && *p != '\\r') p++;\n"
        "            if (*p) *p++ = 0;\n"
        "        }\n"
        "        n++;\n"
        "    }\n"
        "    return n;\n"
        "}\n\n"
        "static int csv_col_index(CsvData *d, const char *name) {\n"
        "    for (int i = 0; i < d->nhdr; i++)\n"
        "        if (!strcmp(d->hdr[i], name)) return i;\n"
        "    return -1;\n"
        "}\n\n"
        "static const char *csv_field(CsvData *d, const char *name) {\n"
        "    int idx = csv_col_index(d, name);\n"
        "    if (idx < 0 || idx >= d->nfields) return \"\";\n"
        "    return d->fields[idx];\n"
        "}\n\n"
        "static void csv_open(CsvData *d, const char *path) {\n"
        "    d->fp = fopen(path, \"r\");\n"
        "    if (!d->fp) { fprintf(stderr, \"Error: cannot open %%s\\n\", path); exit(1); }\n"
        "    if (!fgets(d->header_buf, MAX_LINE, d->fp)) { fclose(d->fp); exit(1); }\n"
        "    d->nhdr = split_csv(d->header_buf, d->hdr, MAX_FIELDS);\n"
        "    for (int i = 0; i < d->nhdr; i++) {\n"
        "        while (*d->hdr[i] == ' ') d->hdr[i]++;\n"
        "        char *e = d->hdr[i] + strlen(d->hdr[i]) - 1;\n"
        "        while (e > d->hdr[i] && (*e == ' ' || *e == '\\n' || *e == '\\r')) *e-- = 0;\n"
        "    }\n"
        "    d->row_index = 0;\n"
        "}\n\n"
        "static int csv_next(CsvData *d) {\n"
        "    if (!fgets(d->line, MAX_LINE, d->fp)) return 0;\n"
        "    d->nfields = split_csv(d->line, d->fields, MAX_FIELDS);\n"
        "    d->row_index++;\n"
        "    return 1;\n"
        "}\n\n"
    );
}

#define MAX_ALIASES 16
typedef struct {
    char alias[MAX_STR];
    char csv[MAX_STR];
} Alias;
static Alias aliases[MAX_ALIASES];
static int naliases;

static const char *resolve_alias(const char *name) {
    for (int i = naliases - 1; i >= 0; i--)
        if (!strcmp(aliases[i].alias, name)) return aliases[i].csv;
    return name;
}

static void push_alias(const char *alias, const char *csv) {
    strcpy(aliases[naliases].alias, alias);
    strcpy(aliases[naliases].csv, csv);
    naliases++;
}

static void emit_condition(FILE *out, Condition *c, const char *csv_var) {
    const char *src = csv_var;
    if (c->obj[0]) src = resolve_alias(c->obj);
    if (c->val_is_num) {
        fprintf(out, "(atof(csv_field(&%s, \"%s\")) %s %g)", src, c->col, op_str(c->op), c->nval);
    } else {
        if (c->op == TOK_OP_EQ || c->op == TOK_ASSIGN)
            fprintf(out, "(!strcmp(csv_field(&%s, \"%s\"), \"%s\"))", src, c->col, c->sval);
        else if (c->op == TOK_OP_NEQ)
            fprintf(out, "(strcmp(csv_field(&%s, \"%s\"), \"%s\") != 0)", src, c->col, c->sval);
        else
            fprintf(out, "(strcmp(csv_field(&%s, \"%s\"), \"%s\") %s 0)", src, c->col, c->sval, op_str(c->op));
    }
}

static void emit_stmts(Stmt *stmts, int n, FILE *out, const char *current_csv);

static void emit_stmt(Stmt *s, FILE *out, const char *current_csv) {
    switch (s->type) {
    case STMT_VAR:
        ind(out);
        if (s->is_num)
            fprintf(out, "double %s = %g;\n", s->name, s->num_val);
        else
            fprintf(out, "const char *%s = \"%s\";\n", s->name, s->str_val);
        break;

    case STMT_GET:
        has_any_csv = 1;
        ind(out);
        fprintf(out, "CsvData %s;\n", s->name);
        ind(out);
        fprintf(out, "csv_open(&%s, \"%s\");\n\n", s->name, s->str_val);
        break;

    case STMT_IF:
        ind(out);
        fprintf(out, "if (");
        for (int i = 0; i < s->nconds; i++) {
            if (i > 0)
                fprintf(out, " %s ", s->logic[i-1] == TOK_AND ? "&&" : "||");
            const char *cv = s->conds[i].obj[0] ? resolve_alias(s->conds[i].obj) : current_csv;
            emit_condition(out, &s->conds[i], cv);
        }
        fprintf(out, ") {\n");
        indent_level++;
        emit_stmts(s->body, s->nbody, out, current_csv);
        indent_level--;
        ind(out);
        fprintf(out, "}\n");
        break;

    case STMT_FOR:
        ind(out);
        fprintf(out, "rewind(%s.fp);\n", s->name3);
        ind(out);
        fprintf(out, "if (fgets(%s.line, MAX_LINE, %s.fp)) {}\n", s->name3, s->name3);
        ind(out);
        fprintf(out, "%s.row_index = 0;\n", s->name3);
        ind(out);
        fprintf(out, "while (csv_next(&%s)) {\n", s->name3);
        indent_level++;
        ind(out);
        fprintf(out, "long %s = %s.row_index - 1;\n", s->name, s->name3);
        ind(out);
        fprintf(out, "(void)%s;\n", s->name);
        push_alias(s->name2, s->name3);
        emit_stmts(s->body, s->nbody, out, s->name3);
        naliases--;
        indent_level--;
        ind(out);
        fprintf(out, "}\n");
        break;

    case STMT_SELECT: {
        const char *src = s->source[0] ? s->source : current_csv;
        if (!src || !src[0]) src = "_default";

        ind(out);
        fprintf(out, "/* select query */\n");
        ind(out);
        fprintf(out, "rewind(%s.fp);\n", src);
        ind(out);
        fprintf(out, "if (fgets(%s.line, MAX_LINE, %s.fp)) {}\n", src, src);
        ind(out);
        fprintf(out, "%s.row_index = 0;\n", src);

        /* print header */
        ind(out);
        if (s->select_all) {
            fprintf(out, "for (int _i = 0; _i < %s.nhdr; _i++) {\n", src);
            indent_level++;
            ind(out); fprintf(out, "if (_i) printf(\"\\t\");\n");
            ind(out); fprintf(out, "printf(\"%%s\", %s.hdr[_i]);\n", src);
            indent_level--;
            ind(out); fprintf(out, "}\n");
            ind(out); fprintf(out, "printf(\"\\n\");\n");
        } else {
            for (int i = 0; i < s->ncols; i++) {
                if (i) { ind(out); fprintf(out, "printf(\"\\t\");\n"); }
                ind(out); fprintf(out, "printf(\"%s\");\n", s->cols[i]);
            }
            ind(out); fprintf(out, "printf(\"\\n\");\n");
        }

        if (s->has_limit) {
            ind(out); fprintf(out, "{ long _printed = 0;\n");
        }

        ind(out);
        fprintf(out, "while (csv_next(&%s)) {\n", src);
        indent_level++;

        if (s->nconds > 0) {
            ind(out);
            fprintf(out, "int _pass = ");
            for (int i = 0; i < s->nconds; i++) {
                if (i > 0)
                    fprintf(out, " %s ", s->logic[i-1] == TOK_AND ? "&&" : "||");
                emit_condition(out, &s->conds[i], src);
            }
            fprintf(out, ";\n");
            ind(out);
            fprintf(out, "if (!_pass) continue;\n");
        }

        if (s->select_all) {
            ind(out);
            fprintf(out, "for (int _i = 0; _i < %s.nhdr; _i++) {\n", src);
            indent_level++;
            ind(out); fprintf(out, "if (_i) printf(\"\\t\");\n");
            ind(out); fprintf(out, "printf(\"%%s\", %s.fields[_i]);\n", src);
            indent_level--;
            ind(out); fprintf(out, "}\n");
            ind(out); fprintf(out, "printf(\"\\n\");\n");
        } else {
            for (int i = 0; i < s->ncols; i++) {
                if (i) { ind(out); fprintf(out, "printf(\"\\t\");\n"); }
                ind(out); fprintf(out, "printf(\"%%s\", csv_field(&%s, \"%s\"));\n", src, s->cols[i]);
            }
            ind(out); fprintf(out, "printf(\"\\n\");\n");
        }

        if (s->has_limit) {
            ind(out); fprintf(out, "if (++_printed >= %d) break;\n", s->limit_n);
        }

        indent_level--;
        ind(out);
        fprintf(out, "}\n");
        if (s->has_limit) {
            ind(out); fprintf(out, "}\n");
        }
        break;
    }

    case STMT_SHOW:
        if (current_csv && current_csv[0]) {
            ind(out);
            fprintf(out, "for (int _i = 0; _i < %s.nhdr; _i++) {\n", current_csv);
            indent_level++;
            ind(out); fprintf(out, "if (_i) printf(\"\\t\");\n");
            ind(out); fprintf(out, "printf(\"%%s\", %s.fields[_i]);\n", current_csv);
            indent_level--;
            ind(out); fprintf(out, "}\n");
            ind(out); fprintf(out, "printf(\"\\n\");\n");
        }
        break;

    case STMT_COUNT:
        ind(out);
        fprintf(out, "printf(\"Rows: %%ld\\n\", %s.row_index);\n",
            current_csv && current_csv[0] ? current_csv : "_default");
        break;

    case STMT_PRINT:
        ind(out);
        if (s->print_is_string) {
            fprintf(out, "printf(\"%%s\\n\", \"%s\");\n", s->str_val);
        } else if (s->print_field[0]) {
            fprintf(out, "printf(\"%%s\\n\", csv_field(&%s, \"%s\"));\n", resolve_alias(s->print_obj), s->print_field);
        } else if (s->print_obj[0]) {
            fprintf(out, "printf(\"%%s\\n\", %s);\n", s->print_obj);
        }
        break;
    }
}

static void emit_stmts(Stmt *stmts, int n, FILE *out, const char *current_csv) {
    for (int i = 0; i < n; i++)
        emit_stmt(&stmts[i], out, current_csv);
}

static void emit_c(Stmt *stmts, int n, FILE *out) {
    has_any_csv = 0;
    indent_level = 1;

    /* scan for CSV usage */
    for (int i = 0; i < n; i++) {
        if (stmts[i].type == STMT_GET || stmts[i].type == STMT_SELECT ||
            stmts[i].type == STMT_FOR) {
            has_any_csv = 1;
            break;
        }
    }

    emit_csv_helpers(out);
    fprintf(out, "int main(void) {\n");
    emit_stmts(stmts, n, out, "");
    fprintf(out, "    return 0;\n");
    fprintf(out, "}\n");
}

/* ── Main ── */

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "kern — Data query language\n");
        fprintf(stderr, "Usage: kern <program.krn> [-o output]\n\n");
        fprintf(stderr, "  kern query.krn          compile and run\n");
        fprintf(stderr, "  kern query.krn -o bin   compile only\n\n");
        fprintf(stderr, "Example .krn file:\n");
        fprintf(stderr, "  get data = \"ventas.csv\"\n");
        fprintf(stderr, "  select producto, cantidad from data\n");
        fprintf(stderr, "  where precio > 1000\n");
        fprintf(stderr, "  limit 10\n\n");
        fprintf(stderr, "  for i row in data {\n");
        fprintf(stderr, "      if (row.precio > 500) {\n");
        fprintf(stderr, "          print row.producto\n");
        fprintf(stderr, "      }\n");
        fprintf(stderr, "  }\n");
        return 1;
    }

    const char *src_path = argv[1];
    const char *out_name = NULL;
    int run_after = 1;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) {
            out_name = argv[++i];
            run_after = 0;
        }
    }

    /* read source */
    FILE *f = fopen(src_path, "r");
    if (!f) { fprintf(stderr, "kern: cannot open %s\n", src_path); return 1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    char *src = malloc(sz + 1);
    if ((long)fread(src, 1, sz, f) != sz) { fprintf(stderr, "kern: read error\n"); return 1; }
    src[sz] = 0;
    fclose(f);

    /* compile */
    tokenize(src);
    free(src);

    int nstmts;
    pos = 0;
    Stmt *stmts = parse_stmts(&nstmts);

    /* write C to temp file */
    char c_path[256];
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir) tmpdir = "/tmp";
    snprintf(c_path, sizeof(c_path), "%s/kern_%d.c", tmpdir, (int)getpid());
    FILE *c_out = fopen(c_path, "w");
    if (!c_out) {
        snprintf(c_path, sizeof(c_path), ".kern_%d.c", (int)getpid());
        c_out = fopen(c_path, "w");
    }
    if (!c_out) { fprintf(stderr, "kern: cannot create temp file\n"); return 1; }
    emit_c(stmts, nstmts, c_out);
    fclose(c_out);

    /* compile C to binary */
    char bin_path[256];
    if (out_name) {
        strncpy(bin_path, out_name, sizeof(bin_path) - 1);
        bin_path[sizeof(bin_path) - 1] = 0;
    } else {
        snprintf(bin_path, sizeof(bin_path), "%s/kern_%d", tmpdir, (int)getpid());
    }

    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "cc -O2 -o '%s' '%s' -lm 2>&1", bin_path, c_path);
    int rc = system(cmd);
    unlink(c_path);

    if (rc != 0) {
        fprintf(stderr, "kern: compilation failed\n");
        return 1;
    }

    if (run_after) {
        rc = system(bin_path);
        unlink(bin_path);
        return WIFEXITED(rc) ? WEXITSTATUS(rc) : 1;
    }

    printf("Compiled: %s -> %s\n", src_path, bin_path);
    free(stmts);
    return 0;
}
