#ifndef MINIDB_H
#define MINIDB_H

#include <stdbool.h>
#include <stdint.h>

#define DB_ERROR_SIZE 256
#define DB_NAME_BYTES 64
#define DB_BRANCH_BYTES 16

typedef struct Database Database;

typedef struct {
    int32_t id;
    char name[DB_NAME_BYTES];
    char branch[DB_BRANCH_BYTES];
} Student;

typedef struct {
    uint64_t comparisons;
    uint64_t page_visits;
} LookupStats;

typedef bool (*RowVisitor)(const Student *row, void *context);

/* One handle owns the file until closed. On open/close failure, read error. */
Database *db_open(const char *path, char error[DB_ERROR_SIZE]);
bool db_close(Database *db, char error[DB_ERROR_SIZE]);
const char *db_error(const Database *db);
bool db_create_students(Database *db);
bool db_insert(Database *db, const Student *row);
bool db_lookup(Database *db, int32_t id, bool use_index, Student *row,
               bool *found, LookupStats *stats);
bool db_select(Database *db, bool ordered, RowVisitor visit, void *context,
               LookupStats *stats);
#endif

