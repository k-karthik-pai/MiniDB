#ifndef MINIDB_INTERNAL_H
#define MINIDB_INTERNAL_H

#include "db.h"
#include <stdio.h>
#include <string.h>

#define PAGE_SIZE 4096u
#define CACHE_SIZE 64u
#define HEADER_SIZE 16u
#define ROW_SIZE (4u + DB_NAME_BYTES + DB_BRANCH_BYTES)
#define ROW_CAP ((PAGE_SIZE - HEADER_SIZE) / ROW_SIZE)
#define LEAF_CAP ((PAGE_SIZE - HEADER_SIZE) / 12u)
#define INNER_CAP ((PAGE_SIZE - HEADER_SIZE) / 8u)
#define TREE_DEPTH_LIMIT 16u
#define TX_LIMIT (2u * TREE_DEPTH_LIMIT + 5u)

enum { PAGE_TABLE = 1, PAGE_DATA, PAGE_LEAF, PAGE_INNER };
typedef unsigned char Byte;
typedef struct {
    Byte bytes[PAGE_SIZE];
    uint64_t used;
    uint32_t id, pins;
    bool valid, dirty;
} Frame;

typedef struct {
    Frame *frame;
    Byte before[PAGE_SIZE];
    bool dirty;
} Change;

struct Database {
    FILE *file;
    uint32_t pages, start_pages, root, first, last, rows;
    uint64_t tick;
    bool created, writing, io_failed;
    char error[DB_ERROR_SIZE];
    Frame cache[CACHE_SIZE];
    Change changes[TX_LIMIT];
    unsigned changed;
};

static inline uint32_t read_u32(const Byte *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline void write_u32(Byte *p, uint32_t value) {
    for (unsigned i = 0; i < 4; i++) p[i] = (Byte)(value >> (8 * i));
}
static inline int32_t read_key(const Byte *p) {
    uint32_t v = read_u32(p);
    return v <= INT32_MAX ? (int32_t)v : (int32_t)((int64_t)v - INT64_C(4294967296));
}
static inline uint32_t count_of(const Frame *f) { return read_u32(f->bytes + 4); }
static inline uint32_t link_of(const Frame *f) { return read_u32(f->bytes + 8); }
static inline void set_count(Frame *f, uint32_t n) { write_u32(f->bytes + 4, n); }
static inline void set_link(Frame *f, uint32_t n) { write_u32(f->bytes + 8, n); }
static inline void unpin(Frame *f) { f->pins--; }

bool fail(Database *db, const char *reason);
Frame *fetch(Database *db, uint32_t id, LookupStats *stats);
Frame *fetch_node(Database *db, uint32_t id, LookupStats *stats);
Frame *fetch_data(Database *db, uint32_t id, LookupStats *stats);
bool tx_begin(Database *db);
Frame *tx_edit(Database *db, uint32_t id);
Frame *tx_new(Database *db, Byte kind);
void tx_end(Database *db, bool commit);
bool read_student(Database *db, uint32_t page, uint32_t slot, int32_t key,
                  LookupStats *stats, Student *row);
typedef struct {
    uint32_t nodes[TREE_DEPTH_LIMIT], positions[TREE_DEPTH_LIMIT];
    unsigned depth;
    uint32_t leaf, slot;
    bool found;
} TreePath;
bool tree_find(Database *db, int32_t id, TreePath *path, LookupStats *stats,
               uint32_t *row_page, uint32_t *row_slot);
bool tree_insert(Database *db, const TreePath *path, int32_t id,
                 uint32_t page, uint32_t slot, uint32_t *root);
bool tree_walk(Database *db, RowVisitor visit, void *ctx, LookupStats *stats);
#endif

