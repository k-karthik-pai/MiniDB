#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "db.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
typedef LARGE_INTEGER Stamp;
static Stamp now(void) { Stamp t; QueryPerformanceCounter(&t); return t; }
static double micros(Stamp a, Stamp b) {
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    return (double)(b.QuadPart - a.QuadPart) * 1e6 / frequency.QuadPart;
}
#else
#include <time.h>
typedef struct timespec Stamp;
static Stamp now(void) { Stamp t; clock_gettime(CLOCK_MONOTONIC, &t); return t; }
static double micros(Stamp a, Stamp b) {
    return (b.tv_sec - a.tv_sec) * 1e6 + (b.tv_nsec - a.tv_nsec) / 1e3;
}
#endif

enum { QUERIES = 200, REPEATS = 5 };
static uint32_t random_step(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return *state = x;
}

static void shuffle(int32_t *keys, size_t count, uint32_t *state) {
    for (size_t remaining = count; remaining > 1; remaining--) {
        size_t j = random_step(state) % remaining;
        int32_t tmp = keys[j];
        keys[j] = keys[remaining - 1];
        keys[remaining - 1] = tmp;
    }
}

static Student example(int32_t id) {
    static const char *branches[] = {"CSE","ECE","ME","ISE"};
    Student row = {.id = id};
    snprintf(row.name, sizeof(row.name), "Student %" PRId32, id);
    snprintf(row.branch, sizeof(row.branch), "%s", branches[(uint32_t)id / 2 % 4]);
    return row;
}

static bool same_student(const Student *a, const Student *b) {
    return a->id == b->id && !strcmp(a->name,b->name) && !strcmp(a->branch,b->branch);
}

static Database *open_db(const char *path) {
    char error[DB_ERROR_SIZE];
    Database *db = db_open(path, error);
    if (!db) fprintf(stderr, "%s\n", error);
    return db;
}
static bool close_db(Database *db, bool ok) {
    char error[DB_ERROR_SIZE];
    if (!db_close(db, error)) { fprintf(stderr, "%s\n", error); return false; }
    return ok;
}

static bool build(const char *path, const int32_t *keys, uint32_t size) {
    Database *db = open_db(path);
    if (!db) return false;
    bool ok = db_create_students(db);
    for (uint32_t i = 0; ok && i < size; i++) {
        Student row = example(keys[i]);
        ok = db_insert(db, &row);
    }
    if (!ok) fprintf(stderr, "%s\n", db_error(db));
    return close_db(db, ok);
}

static bool verify(const char *path, int32_t probes[2][QUERIES]) {
    Database *db = open_db(path);
    if (!db) return false;
    for (int hit = 0; hit < 2; hit++) {
        for (int i = 0; i < QUERIES; i++) {
            int32_t key = probes[hit][i];
            Student expected = example(key);
            for (int mode = 0; mode < 2; mode++) {
                Student row;
                bool found;
                LookupStats stats;
                if (!db_lookup(db, key, mode != 0, &row, &found, &stats)) {
                    fprintf(stderr, "%s\n", db_error(db)); return close_db(db, false);
                }
                if (found != (hit != 0) || (found && !same_student(&row, &expected))) {
                    fprintf(stderr, "verification failed for key %" PRId32 "\n", key);
                    return close_db(db, false);
                }
            }
        }
    }
    return close_db(db, true);
}

static bool batch(const char *path, const int32_t *keys, uint32_t size,
                  int round, bool hit, bool indexed) {
    Database *db = open_db(path); /* A fresh MiniDB page cache for each method. */
    if (!db) return false;
    uint64_t compares = 0, visits = 0;
    int matches = 0;
    Stamp start = now();
    for (int i = 0; i < QUERIES; i++) {
        Student row;
        bool found;
        LookupStats stats;
        if (!db_lookup(db, keys[i], indexed, &row, &found, &stats)) {
            fprintf(stderr, "%s\n", db_error(db)); return close_db(db, false);
        }
        matches += found;
        compares += stats.comparisons;
        visits += stats.page_visits;
    }
    Stamp end = now();
    if (matches != (hit ? QUERIES : 0)) {
        fputs("unexpected timed result count\n", stderr); return close_db(db, false);
    }
    if (!close_db(db, true)) return false;
    printf("%" PRIu32 ",%d,%s,%s,%d,%.6f,%.4f,%.4f\n", size, round,
           hit ? "hit" : "miss", indexed ? "index" : "scan", QUERIES,
           micros(start, end) / QUERIES, (double)compares / QUERIES, (double)visits / QUERIES);
    return true;
}

int main(int argc, char **argv) {
    if (argc != 3) { fputs("Usage: minidb-bench NEW_DATABASE ROW_COUNT\n", stderr); return 2; }
    char *end;
    long parsed = strtol(argv[2], &end, 10);
    if (*end || parsed < QUERIES || parsed > 1000000) {
        fputs("row count must be 200..1000000\n", stderr); return 2;
    }
    uint32_t size = (uint32_t)parsed;
    int32_t *keys = malloc(size * sizeof(*keys));
    if (!keys) return 1;
    for (uint32_t i = 0; i < size; i++) keys[i] = (int32_t)(2 * i);
    uint32_t seed = UINT32_C(20261126);
    shuffle(keys, size, &seed);
    bool ok = build(argv[1], keys, size);
    int32_t probes[2][QUERIES];
    shuffle(keys, size, &seed);
    for (int i = 0; i < QUERIES; i++) {
        probes[1][i] = keys[i];
        probes[0][i] = keys[i] + 1; /* Missing odd IDs interleaved with present even IDs. */
    }
    free(keys);
    if (!ok || !verify(argv[1], probes)) return 1;
    puts("rows,round,outcome,method,queries,us_per_lookup,comparisons_per_lookup,page_visits_per_lookup");
    for (int round = 1; round <= REPEATS; round++) {
        for (int hit = 1; hit >= 0; hit--) {
            for (int order = 0; order < 2; order++) {
                bool indexed = (round + order) % 2 == 0;
                if (!batch(argv[1], probes[hit], size, round, hit != 0, indexed)) return 1;
            }
        }
    }
    return 0;
}

