/*
 * kern — Kern language: .krn → C → native binary
 * Usage: kern program.krn [-o output]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/wait.h>

#define MAX_TOKENS  4096
#define MAX_COLS    64
#define MAX_CONDS   32
#define MAX_STR     512

/* ── Token types ── */
enum TokenType {
    TOK_LOAD, TOK_SELECT, TOK_WHERE, TOK_SHOW, TOK_LIMIT, TOK_COUNT,
    TOK_AND, TOK_OR,
    TOK_IDENT, TOK_STRING, TOK_NUMBER,
    TOK_COMMA, TOK_STAR,
    TOK_OP_EQ, TOK_OP_NEQ, TOK_OP_GT, TOK_OP_LT, TOK_OP_GTE, TOK_OP_LTE,
    TOK_EOF
};

typedef struct {
    enum TokenType type;
    char sval[MAX_STR];
    double nval;
} Token;

/* ── AST ── */
typedef struct {
    char col[MAX_STR];
    int op; /* TOK_OP_* */
    int val_is_num;
    char sval[MAX_STR];
    double nval;
} Condition;

typedef struct {
    char csv_path[MAX_STR];
    int select_all;
    int ncols;
    char cols[MAX_COLS][MAX_STR];
    int nconds;
    Condition conds[MAX_CONDS];
    int logic[MAX_CONDS]; /* TOK_AND or TOK_OR between conds */
    int has_limit;
    int limit_n;
    int do_show;
    int do_count;
} Program;

/* ── Lexer ── */

static Token tokens[MAX_TOKENS];
static int ntokens;

static void add_token(enum TokenType t, const char *s, double n) {
    Token *tk = &tokens[ntokens++];
    tk->type = t;
    if (s) strncpy(tk->sval, s, MAX_STR - 1);
    else tk->sval[0] = 0;
    tk->nval = n;
}

static int is_keyword(const char *w) {
    if (!strcasecmp(w, "LOAD"))   return TOK_LOAD;
    if (!strcasecmp(w, "SELECT")) return TOK_SELECT;
    if (!strcasecmp(w, "WHERE"))  return TOK_WHERE;
    if (!strcasecmp(w, "SHOW"))   return TOK_SHOW;
    if (!strcasecmp(w, "LIMIT"))  return TOK_LIMIT;
    if (!strcasecmp(w, "COUNT"))  return TOK_COUNT;
    if (!strcasecmp(w, "AND"))    return TOK_AND;
    if (!strcasecmp(w, "OR"))     return TOK_OR;
    return -1;
}

static void tokenize(const char *src) {
    ntokens = 0;
    int i = 0, len = strlen(src);
    while (i < len) {
        if (src[i] == ' ' || src[i] == '\t' || src[i] == '\n' || src[i] == '\r') { i++; continue; }
        if (src[i] == ',') { add_token(TOK_COMMA, NULL, 0); i++; continue; }
        if (src[i] == '*') { add_token(TOK_STAR, NULL, 0); i++; continue; }
        if (src[i] == '"') {
            i++;
            int start = i;
            while (i < len && src[i] != '"') i++;
            char buf[MAX_STR] = {0};
            int n = i - start;
            if (n >= MAX_STR) n = MAX_STR - 1;
            memcpy(buf, src + start, n);
            add_token(TOK_STRING, buf, 0);
            i++;
            continue;
        }
        if (src[i] == '!' && i+1 < len && src[i+1] == '=') {
            add_token(TOK_OP_NEQ, "!=", 0); i += 2; continue;
        }
        if (src[i] == '>' && i+1 < len && src[i+1] == '=') {
            add_token(TOK_OP_GTE, ">=", 0); i += 2; continue;
        }
        if (src[i] == '<' && i+1 < len && src[i+1] == '=') {
            add_token(TOK_OP_LTE, "<=", 0); i += 2; continue;
        }
        if (src[i] == '>') { add_token(TOK_OP_GT, ">", 0); i++; continue; }
        if (src[i] == '<') { add_token(TOK_OP_LT, "<", 0); i++; continue; }
        if (src[i] == '=') { add_token(TOK_OP_EQ, "=", 0); i++; continue; }
        if (isdigit(src[i]) || (src[i] == '-' && i+1 < len && isdigit(src[i+1]))) {
            char buf[64] = {0};
            int j = 0;
            if (src[i] == '-') buf[j++] = src[i++];
            while (i < len && (isdigit(src[i]) || src[i] == '.'))
                buf[j++] = src[i++];
            add_token(TOK_NUMBER, buf, atof(buf));
            continue;
        }
        if (isalpha(src[i]) || src[i] == '_') {
            char buf[MAX_STR] = {0};
            int j = 0;
            while (i < len && (isalnum(src[i]) || src[i] == '_'))
                buf[j++] = src[i++];
            int kw = is_keyword(buf);
            if (kw >= 0) add_token(kw, buf, 0);
            else add_token(TOK_IDENT, buf, 0);
            continue;
        }
        fprintf(stderr, "kern: unexpected character '%c'\n", src[i]);
        exit(1);
    }
    add_token(TOK_EOF, NULL, 0);
}

/* ── Parser ── */

static int pos;
static Token *peek(void) { return &tokens[pos]; }
static Token *eat(void) { return &tokens[pos++]; }

static void expect(enum TokenType t) {
    if (peek()->type != t) {
        fprintf(stderr, "kern: unexpected token '%s'\n", peek()->sval);
        exit(1);
    }
}

static void parse(Program *p) {
    memset(p, 0, sizeof(*p));
    p->select_all = 1;
    while (peek()->type != TOK_EOF) {
        if (peek()->type == TOK_LOAD) {
            eat();
            expect(TOK_STRING);
            strcpy(p->csv_path, eat()->sval);
        } else if (peek()->type == TOK_SELECT) {
            eat();
            if (peek()->type == TOK_STAR) {
                eat();
                p->select_all = 1;
            } else {
                p->select_all = 0;
                p->ncols = 0;
                expect(TOK_IDENT);
                strcpy(p->cols[p->ncols++], eat()->sval);
                while (peek()->type == TOK_COMMA) {
                    eat();
                    expect(TOK_IDENT);
                    strcpy(p->cols[p->ncols++], eat()->sval);
                }
            }
        } else if (peek()->type == TOK_WHERE) {
            eat();
            p->nconds = 0;
            /* first condition */
            Condition *c = &p->conds[p->nconds];
            expect(TOK_IDENT);
            strcpy(c->col, eat()->sval);
            c->op = eat()->type;
            if (peek()->type == TOK_STRING) {
                c->val_is_num = 0;
                strcpy(c->sval, eat()->sval);
            } else if (peek()->type == TOK_NUMBER) {
                c->val_is_num = 1;
                c->nval = eat()->nval;
            } else {
                c->val_is_num = 0;
                strcpy(c->sval, eat()->sval);
            }
            p->nconds++;
            while (peek()->type == TOK_AND || peek()->type == TOK_OR) {
                p->logic[p->nconds - 1] = eat()->type;
                c = &p->conds[p->nconds];
                expect(TOK_IDENT);
                strcpy(c->col, eat()->sval);
                c->op = eat()->type;
                if (peek()->type == TOK_STRING) {
                    c->val_is_num = 0;
                    strcpy(c->sval, eat()->sval);
                } else if (peek()->type == TOK_NUMBER) {
                    c->val_is_num = 1;
                    c->nval = eat()->nval;
                } else {
                    c->val_is_num = 0;
                    strcpy(c->sval, eat()->sval);
                }
                p->nconds++;
            }
        } else if (peek()->type == TOK_LIMIT) {
            eat();
            expect(TOK_NUMBER);
            p->has_limit = 1;
            p->limit_n = (int)eat()->nval;
        } else if (peek()->type == TOK_SHOW) {
            eat();
            p->do_show = 1;
        } else if (peek()->type == TOK_COUNT) {
            eat();
            p->do_count = 1;
        } else {
            fprintf(stderr, "kern: unexpected token '%s'\n", peek()->sval);
            exit(1);
        }
    }
}

/* ── Code generator: emit C ── */

static const char *op_str(int op) {
    switch (op) {
        case TOK_OP_EQ:  return "==";
        case TOK_OP_NEQ: return "!=";
        case TOK_OP_GT:  return ">";
        case TOK_OP_LT:  return "<";
        case TOK_OP_GTE: return ">=";
        case TOK_OP_LTE: return "<=";
    }
    return "==";
}

static void emit_c(Program *p, FILE *out) {
    fprintf(out,
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n\n"
        "#define MAX_LINE 65536\n"
        "#define MAX_FIELDS 256\n\n"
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
    );

    fprintf(out, "int main(void) {\n");
    fprintf(out, "    FILE *f = fopen(\"%s\", \"r\");\n", p->csv_path);
    fprintf(out, "    if (!f) { fprintf(stderr, \"Error: cannot open %s\\n\"); return 1; }\n\n", p->csv_path);
    fprintf(out, "    char line[MAX_LINE];\n");
    fprintf(out, "    char *fields[MAX_FIELDS];\n");
    fprintf(out, "    int nfields;\n\n");

    /* read header */
    fprintf(out, "    /* read header */\n");
    fprintf(out, "    if (!fgets(line, MAX_LINE, f)) { fclose(f); return 1; }\n");
    fprintf(out, "    char header_buf[MAX_LINE];\n");
    fprintf(out, "    strcpy(header_buf, line);\n");
    fprintf(out, "    char *hdr[MAX_FIELDS];\n");
    fprintf(out, "    int nhdr = split_csv(header_buf, hdr, MAX_FIELDS);\n\n");

    /* find column indices */
    fprintf(out, "    /* find column indices */\n");
    if (!p->select_all) {
        for (int i = 0; i < p->ncols; i++)
            fprintf(out, "    int idx_%s = -1;\n", p->cols[i]);
    }
    for (int i = 0; i < p->nconds; i++)
        fprintf(out, "    int cidx_%s = -1;\n", p->conds[i].col);

    fprintf(out, "    for (int i = 0; i < nhdr; i++) {\n");
    fprintf(out, "        while (*hdr[i] == ' ') hdr[i]++;\n");
    fprintf(out, "        char *e = hdr[i] + strlen(hdr[i]) - 1;\n");
    fprintf(out, "        while (e > hdr[i] && (*e == ' ' || *e == '\\n' || *e == '\\r')) *e-- = 0;\n");
    if (!p->select_all) {
        for (int i = 0; i < p->ncols; i++)
            fprintf(out, "        if (!strcmp(hdr[i], \"%s\")) idx_%s = i;\n", p->cols[i], p->cols[i]);
    }
    for (int i = 0; i < p->nconds; i++)
        fprintf(out, "        if (!strcmp(hdr[i], \"%s\")) cidx_%s = i;\n", p->conds[i].col, p->conds[i].col);
    fprintf(out, "    }\n\n");

    /* print header */
    if (p->do_show && !p->do_count) {
        fprintf(out, "    /* print header */\n");
        if (p->select_all) {
            fprintf(out, "    for (int i = 0; i < nhdr; i++) {\n");
            fprintf(out, "        if (i) printf(\"\\t\");\n");
            fprintf(out, "        printf(\"%%s\", hdr[i]);\n");
            fprintf(out, "    }\n");
            fprintf(out, "    printf(\"\\n\");\n\n");
        } else {
            for (int i = 0; i < p->ncols; i++) {
                if (i) fprintf(out, "    printf(\"\\t\");\n");
                fprintf(out, "    printf(\"%s\");\n", p->cols[i]);
            }
            fprintf(out, "    printf(\"\\n\");\n\n");
        }
    }

    /* streaming loop */
    fprintf(out, "    long count = 0;\n");
    if (p->has_limit)
        fprintf(out, "    long printed = 0;\n");
    fprintf(out, "    while (fgets(line, MAX_LINE, f)) {\n");
    fprintf(out, "        nfields = split_csv(line, fields, MAX_FIELDS);\n");
    fprintf(out, "        if (nfields < nhdr) continue;\n\n");

    /* conditions */
    if (p->nconds > 0) {
        fprintf(out, "        /* evaluate conditions */\n");
        fprintf(out, "        int _pass = ");
        for (int i = 0; i < p->nconds; i++) {
            if (i > 0) {
                fprintf(out, " %s ", p->logic[i-1] == TOK_AND ? "&&" : "||");
            }
            Condition *c = &p->conds[i];
            if (c->val_is_num) {
                fprintf(out, "(atof(fields[cidx_%s]) %s %g)", c->col, op_str(c->op), c->nval);
            } else {
                if (c->op == TOK_OP_EQ)
                    fprintf(out, "(!strcmp(fields[cidx_%s], \"%s\"))", c->col, c->sval);
                else if (c->op == TOK_OP_NEQ)
                    fprintf(out, "(strcmp(fields[cidx_%s], \"%s\") != 0)", c->col, c->sval);
                else
                    fprintf(out, "(strcmp(fields[cidx_%s], \"%s\") %s 0)", c->col, c->sval, op_str(c->op));
            }
        }
        fprintf(out, ";\n");
        fprintf(out, "        if (!_pass) continue;\n\n");
    }

    fprintf(out, "        count++;\n");

    if (p->do_show && !p->do_count) {
        fprintf(out, "        /* print row */\n");
        if (p->select_all) {
            fprintf(out, "        for (int i = 0; i < nhdr; i++) {\n");
            fprintf(out, "            if (i) printf(\"\\t\");\n");
            fprintf(out, "            printf(\"%%s\", fields[i]);\n");
            fprintf(out, "        }\n");
            fprintf(out, "        printf(\"\\n\");\n");
        } else {
            for (int i = 0; i < p->ncols; i++) {
                if (i) fprintf(out, "        printf(\"\\t\");\n");
                fprintf(out, "        printf(\"%%s\", fields[idx_%s]);\n", p->cols[i]);
            }
            fprintf(out, "        printf(\"\\n\");\n");
        }
    }

    if (p->has_limit) {
        fprintf(out, "        printed++;\n");
        fprintf(out, "        if (printed >= %d) break;\n", p->limit_n);
    }

    fprintf(out, "    }\n\n");

    if (p->do_count)
        fprintf(out, "    printf(\"Rows: %%ld\\n\", count);\n");

    fprintf(out, "    fclose(f);\n");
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
        fprintf(stderr, "  LOAD \"data.csv\"\n");
        fprintf(stderr, "  SELECT name, age\n");
        fprintf(stderr, "  WHERE age > 25\n");
        fprintf(stderr, "  LIMIT 10\n");
        fprintf(stderr, "  SHOW\n");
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
    fread(src, 1, sz, f);
    src[sz] = 0;
    fclose(f);

    /* compile */
    tokenize(src);
    free(src);

    Program prog;
    pos = 0;
    parse(&prog);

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
    emit_c(&prog, c_out);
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
    return 0;
}
