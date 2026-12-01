#include "db.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define is_terminal(f) _isatty(_fileno(f))
#else
#include <unistd.h>
#define is_terminal(f) isatty(STDIN_FILENO)
#endif

#define SQL_LIMIT 16384u

typedef struct {
    const char *p, *error;
} Parser;

typedef enum { CREATE_STUDENTS, INSERT_STUDENT, SELECT_ALL, SELECT_ONE, SELECT_ORDERED } Kind;
typedef struct { Kind kind; Student row; } Statement;
typedef struct {
    Database *db;
    bool use_index;
    LookupStats stats;
    const char *method;
} Shell;

static void spaces(Parser *s) {
    while (isspace((unsigned char)*s->p)) s->p++;
}

static bool word(Parser *s, const char *expected) {
    spaces(s);
    const char *p = s->p;
    for (const char *w = expected; *w; w++, p++)
        if (tolower((unsigned char)*p) != *w) return false;
    if (isalnum((unsigned char)*p) || *p == '_') return false;
    s->p = p;
    return true;
}

static bool symbol(Parser *s, char c) {
    spaces(s);
    if (*s->p != c) return false;
    s->p++;
    return true;
}

static bool integer(Parser *s, int32_t *out) {
    spaces(s);
    char *end;
    errno = 0;
    long long value = strtoll(s->p, &end, 10);
    if (s->p == end || errno == ERANGE || value < INT32_MIN || value > INT32_MAX) {
        s->error = "expected a signed 32-bit integer ID"; return false;
    }
    *out = (int32_t)value;
    s->p = end;
    return true;
}

static bool quoted(Parser *s, char *out, size_t size) {
    if (!symbol(s, '\'')) { s->error = "expected a single-quoted string"; return false; }
    size_t n = 0;
    while (*s->p) {
        unsigned char c = (unsigned char)*s->p++;
        if (c == '\'') {
            if (*s->p != '\'') { out[n] = 0; return true; }
            s->p++;
        }
        if (c < 32 || c == 127) { s->error = "control character in text"; return false; }
        if (n + 1 >= size) { s->error = "text exceeds the column limit"; return false; }
        out[n++] = (char)c;
    }
    s->error = "unterminated string";
    return false;
}

static bool parse(Parser *s, Statement *st) {
    if (word(s, "create")) {
        st->kind = CREATE_STUDENTS;
        if (!(word(s, "table") && word(s, "students") && symbol(s, '(') &&
              word(s, "id") && word(s, "int") && word(s, "primary") && word(s, "key") &&
              symbol(s, ',') && word(s, "name") && word(s, "text") && symbol(s, ',') &&
              word(s, "branch") && word(s, "text") && symbol(s, ')'))) {
            s->error = "expected CREATE TABLE students (id INT PRIMARY KEY, name TEXT, branch TEXT)";
            return false;
        }
    } else if (word(s, "insert")) {
        st->kind = INSERT_STUDENT;
        if (!(word(s, "into") && word(s, "students") && word(s, "values") && symbol(s, '(') &&
              integer(s, &st->row.id) && symbol(s, ',') &&
              quoted(s, st->row.name, sizeof(st->row.name)) && symbol(s, ',') &&
              quoted(s, st->row.branch, sizeof(st->row.branch)) && symbol(s, ')'))) return false;
    } else if (word(s, "select")) {
        st->kind = SELECT_ALL;
        if (!(symbol(s, '*') && word(s, "from") && word(s, "students"))) return false;
        if (word(s, "where")) {
            st->kind = SELECT_ONE;
            if (!(word(s, "id") && symbol(s, '=') && integer(s, &st->row.id))) return false;
        } else if (word(s, "order")) {
            st->kind = SELECT_ORDERED;
            if (!(word(s, "by") && word(s, "id"))) return false;
            (void)word(s, "asc");
        }
    } else { s->error = "expected CREATE, INSERT, or SELECT"; return false; }
    spaces(s);
    if (*s->p) { s->error = "unexpected trailing input"; return false; }
    return true;
}

static bool print_row(const Student *row, void *context) {
    uint64_t *rows = context;
    (*rows)++;
    return printf("%" PRId32 "\t%s\t%s\n", row->id, row->name, row->branch) >= 0;
}

static bool execute(Shell *shell, const char *sql) {
    Parser parser = {sql, "invalid SQL syntax"};
    Statement st = {0};
    if (!parse(&parser, &st)) { fprintf(stderr, "Error: %s\n", parser.error); return false; }
    bool ok;
    if (st.kind == CREATE_STUDENTS) {
        ok = db_create_students(shell->db);
        if (ok) puts("Table created.");
    } else if (st.kind == INSERT_STUDENT) {
        ok = db_insert(shell->db, &st.row);
        if (ok) puts("1 row inserted.");
    } else {
        uint64_t count = 0;
        LookupStats stats;
        const char *method;
        puts("id\tname\tbranch");
        if (st.kind == SELECT_ONE) {
            bool found;
            method = shell->use_index ? "index" : "scan";
            ok = db_lookup(shell->db, st.row.id, shell->use_index, &st.row, &found, &stats);
            if (ok && found && !print_row(&st.row, &count)) return false;
        } else {
            bool ordered = st.kind == SELECT_ORDERED;
            method = ordered ? "ordered index" : "scan";
            ok = db_select(shell->db, ordered, print_row, &count, &stats);
        }
        if (ok) {
            shell->method = method;
            shell->stats = stats;
            printf("%" PRIu64 " row(s).\n", count);
        }
    }
    if (!ok) fprintf(stderr, "Error: %s\n", db_error(shell->db));
    return ok;
}

static bool meta(Shell *shell, char *line, bool *done) {
    size_t len = strlen(line);
    while (len && isspace((unsigned char)line[len-1])) line[--len] = 0;
    if (!strcmp(line, ".exit")) *done = true;
    else if (!strcmp(line, ".mode scan")) shell->use_index = false;
    else if (!strcmp(line, ".mode index")) shell->use_index = true;
    else if (!strcmp(line, ".stats")) {
        if (!shell->method) puts("No completed SELECT.");
        else printf("method=%s comparisons=%" PRIu64 " page_visits=%" PRIu64 "\n",
                    shell->method, shell->stats.comparisons, shell->stats.page_visits);
    } else if (!strcmp(line, ".help")) {
        puts("End SQL statements with a semicolon. Dot commands occupy one line.\n"
             ".mode scan | .mode index    Choose the plan for WHERE id = ...\n"
             ".stats                      Show the last successful SELECT's counters\n"
             ".exit                       Flush and close the database");
    } else { fprintf(stderr, "Error: unknown dot command\n"); return false; }
    return true;
}

/* Recognize statement boundaries outside SQL strings and line comments. */
static bool run(Shell *shell, FILE *input, bool interactive) {
    char buf[SQL_LIMIT + 1];
    size_t n = 0;
    bool quoted_text = false, rejected = false, ok = true, done = false;
    if (interactive) { printf("MiniDB | .help for commands\nminidb> "); fflush(stdout); }
    int c;
    while (!done && (c = fgetc(input)) != EOF) {
        if (!quoted_text && c == '-') {
            int next = fgetc(input);
            if (next == '-') {
                while ((c = fgetc(input)) != EOF && c != '\n') {}
                c = '\n';
            } else if (next != EOF) ungetc(next, input);
        }
        if (!n && !rejected && c == '.') {
            char cmd[128] = ".";
            size_t used = 1;
            bool invalid = false;
            while ((c = fgetc(input)) != EOF && c != '\n') {
                if (used < sizeof(cmd) - 1 && c) cmd[used++] = (char)c;
                else invalid = true;
            }
            cmd[used] = 0;
            if (invalid) { fputs("Error: invalid dot command\n", stderr); ok = false; }
            else if (!meta(shell, cmd, &done)) ok = false;
            c = '\n';
        }
        if (!quoted_text && c == ';') {
            buf[n] = 0;
            if (rejected) { fputs("Error: invalid or oversized SQL statement\n", stderr); ok = false; }
            else if (n && !execute(shell, buf)) ok = false;
            n = 0;
            rejected = false;
            continue;
        }
        if (c == '\'') quoted_text = !quoted_text;
        if (c == '\n' && interactive && !done) {
            printf(n ? "    ... " : "minidb> "); fflush(stdout);
        }
        if (!n && isspace((unsigned char)c)) continue;
        if (!c || n >= SQL_LIMIT) rejected = true;
        else buf[n++] = (char)c;
    }
    if (n || rejected) { fputs("Error: incomplete SQL statement (expected closing quote or semicolon)\n", stderr); ok = false; }
    if (ferror(input)) { fputs("Error: reading SQL input\n", stderr); ok = false; }
    return ok && !ferror(stdout);
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) { fputs("Usage: minidb DATABASE [SCRIPT.sql]\n", stderr); return 2; }
    bool script = argc == 3;
    FILE *input = script ? fopen(argv[2], "rb") : stdin;
    if (!input) { perror("opening SQL script"); return 1; }
    char error[DB_ERROR_SIZE];
    Database *db = db_open(argv[1], error);
    if (!db) {
        fprintf(stderr, "Error: %s\n", error);
        if (script) fclose(input);
        return 1;
    }
    Shell shell = {.db = db, .use_index = true};
    bool ok = run(&shell, input, !script && is_terminal(input));
    if (script) fclose(input);
    if (fflush(stdout) != 0) { perror("writing output"); ok = false; }
    if (!db_close(db, error)) { fprintf(stderr, "Error: %s\n", error); ok = false; }
    return ok ? 0 : 1;
}

