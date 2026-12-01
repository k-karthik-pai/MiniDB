#include "internal.h"
#include <limits.h>

Frame *fetch_data(Database *db, uint32_t id, LookupStats *stats) {
    if (id < 2) { fail(db, "invalid data page reference"); return NULL; }
    Frame *f = fetch(db, id, stats);
    if (f && (f->bytes[0] != PAGE_DATA || !count_of(f) || count_of(f) > ROW_CAP)) {
        unpin(f); fail(db, "invalid data page"); return NULL;
    }
    return f;
}

static bool decode(Database *db, const Byte *p, Student *row) {
    row->id = read_key(p);
    memcpy(row->name, p + 4, DB_NAME_BYTES);
    memcpy(row->branch, p + 4 + DB_NAME_BYTES, DB_BRANCH_BYTES);
    if (!memchr(row->name, 0, DB_NAME_BYTES) || !memchr(row->branch, 0, DB_BRANCH_BYTES))
        return fail(db, "invalid text in stored row");
    return true;
}

bool read_student(Database *db, uint32_t page, uint32_t slot, int32_t key,
                  LookupStats *stats, Student *row) {
    Frame *f = fetch_data(db, page, stats);
    if (!f) return false;
    bool ok = slot < count_of(f) || fail(db, "index references invalid slot");
    if (ok) ok = decode(db, f->bytes + HEADER_SIZE + slot * ROW_SIZE, row);
    if (ok && row->id != key) ok = fail(db, "index key disagrees with row");
    unpin(f);
    return ok;
}

bool db_create_students(Database *db) {
    if (db->created) return fail(db, "table students already exists");
    if (!tx_begin(db)) return false;
    Frame *table = tx_edit(db, 1);
    Frame *root = table ? tx_new(db, PAGE_LEAF) : NULL;
    if (root) {
        table->bytes[1] = 1;
        write_u32(table->bytes + 4, root->id);
        db->root = root->id;
        db->created = true;
    }
    tx_end(db, root != NULL);
    return root != NULL;
}

bool db_insert(Database *db, const Student *row) {
    if (!db->created) return fail(db, "table students does not exist");
    if (!memchr(row->name, 0, DB_NAME_BYTES) || !memchr(row->branch, 0, DB_BRANCH_BYTES))
        return fail(db, "text exceeds the column limit");
    TreePath path;
    uint32_t unused_page, unused_slot;
    if (!tree_find(db, row->id, &path, NULL, &unused_page, &unused_slot)) return false;
    if (path.found) return fail(db, "duplicate primary key");
    if (db->rows == UINT32_MAX) return fail(db, "table row limit reached");
    if (!tx_begin(db)) return false;

    uint32_t first = db->first, root = db->root;
    Frame *table = tx_edit(db, 1);
    if (!table) goto rollback;
    Frame *data = db->last ? tx_edit(db, db->last) : NULL;
    if (db->last && !data) goto rollback;
    if (data && (data->bytes[0] != PAGE_DATA || !count_of(data) ||
                 count_of(data) > ROW_CAP || link_of(data))) {
        fail(db, "invalid last data page"); goto rollback;
    }
    if (!data || count_of(data) == ROW_CAP) {
        Frame *next = tx_new(db, PAGE_DATA);
        if (!next) goto rollback;
        if (data) set_link(data, next->id);
        else first = next->id;
        data = next;
    }
    uint32_t slot = count_of(data);
    Byte *encoded = data->bytes + HEADER_SIZE + slot * ROW_SIZE;
    memset(encoded, 0, ROW_SIZE);
    write_u32(encoded, (uint32_t)row->id);
    memcpy(encoded + 4, row->name, strlen(row->name));
    memcpy(encoded + 4 + DB_NAME_BYTES, row->branch, strlen(row->branch));
    set_count(data, slot + 1);
    if (!tree_insert(db, &path, row->id, data->id, slot, &root)) goto rollback;

    db->root = root;
    db->first = first;
    db->last = data->id;
    db->rows++;
    write_u32(table->bytes + 4, root);
    write_u32(table->bytes + 8, first);
    write_u32(table->bytes + 12, data->id);
    write_u32(table->bytes + 16, db->rows);
    tx_end(db, true);
    return true;
rollback:
    tx_end(db, false);
    return false;
}

/* A cursor pins one data page while stepping over its slots. */
static bool scan(Database *db, const int32_t *needle, Student *match, bool *found,
                 RowVisitor visit, void *ctx, LookupStats *stats) {
    uint32_t page = db->first;
    uint64_t seen = 0;
    while (page) {
        Frame *f = fetch_data(db, page, stats);
        if (!f) return false;
        uint32_t count = count_of(f);
        if (seen + count > db->rows) { unpin(f); return fail(db, "invalid data page chain"); }
        for (uint32_t slot = 0; slot < count; slot++) {
            const Byte *p = f->bytes + HEADER_SIZE + slot * ROW_SIZE;
            if (needle) {
                stats->comparisons++;
                if (read_key(p) != *needle) continue;
                bool ok = decode(db, p, match);
                *found = ok;
                unpin(f);
                return ok;
            }
            Student row;
            if (!decode(db, p, &row)) { unpin(f); return false; }
            if (!visit(&row, ctx)) { unpin(f); return fail(db, "row output failed"); }
        }
        seen += count;
        page = link_of(f);
        unpin(f);
    }
    return seen == db->rows || fail(db, "table row count disagrees with data pages");
}

bool db_lookup(Database *db, int32_t id, bool use_index, Student *row, bool *found,
               LookupStats *stats) {
    *stats = (LookupStats){0};
    *found = false;
    if (!db->created) return fail(db, "table students does not exist");
    if (!use_index) return scan(db, &id, row, found, NULL, NULL, stats);
    TreePath path;
    uint32_t page, slot;
    if (!tree_find(db, id, &path, stats, &page, &slot)) return false;
    if (!path.found) return true;
    if (!read_student(db, page, slot, id, stats, row)) return false;
    *found = true;
    return true;
}

bool db_select(Database *db, bool ordered, RowVisitor visit, void *ctx, LookupStats *stats) {
    *stats = (LookupStats){0};
    if (!db->created) return fail(db, "table students does not exist");
    if (ordered) return tree_walk(db, visit, ctx, stats);
    return scan(db, NULL, NULL, NULL, visit, ctx, stats);
}

