#include "internal.h"

#define LEAF_WIDTH 12u
#define INNER_WIDTH 8u

Frame *fetch_node(Database *db, uint32_t id, LookupStats *stats) {
    if (id < 2) { fail(db, "invalid tree page reference"); return NULL; }
    Frame *f = fetch(db, id, stats);
    if (!f) return NULL;
    bool valid = f->bytes[0] == PAGE_LEAF ? count_of(f) <= LEAF_CAP :
        f->bytes[0] == PAGE_INNER && count_of(f) > 0 && count_of(f) <= INNER_CAP;
    if (!valid) { unpin(f); fail(db, "invalid B+ tree node"); return NULL; }
    return f;
}

static Byte *entry(Frame *f, uint32_t pos, uint32_t width) {
    return f->bytes + HEADER_SIZE + pos * width;
}

/* Internal separators are the minimum key of the child to their right. */
static uint32_t position(Frame *f, int32_t key, bool inner, LookupStats *stats) {
    uint32_t lo = 0, hi = count_of(f);
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int32_t v = read_key(entry(f, mid, inner ? INNER_WIDTH : LEAF_WIDTH));
        if (stats) stats->comparisons++;
        if (v < key || (inner && v == key)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

bool tree_find(Database *db, int32_t id, TreePath *path, LookupStats *stats,
               uint32_t *row_page, uint32_t *row_slot) {
    path->depth = 0;
    uint32_t page = db->root;
    for (;;) {
        Frame *f = fetch_node(db, page, stats);
        if (!f) return false;
        bool inner = f->bytes[0] == PAGE_INNER;
        uint32_t pos = position(f, id, inner, stats);
        if (!inner) {
            path->leaf = page;
            path->slot = pos;
            path->found = false;
            if (pos < count_of(f)) {
                Byte *p = entry(f, pos, LEAF_WIDTH);
                if (stats) stats->comparisons++;
                path->found = read_key(p) == id;
                if (path->found) { *row_page = read_u32(p + 4); *row_slot = read_u32(p + 8); }
            }
            unpin(f);
            return true;
        }
        if (path->depth == TREE_DEPTH_LIMIT) { unpin(f); return fail(db, "invalid tree depth"); }
        path->nodes[path->depth] = page;
        path->positions[path->depth++] = pos;
        page = pos ? read_u32(entry(f, pos - 1, INNER_WIDTH) + 4) : link_of(f);
        unpin(f);
    }
}

/* The scratch page allows one extra entry during a split without ever
   writing beyond a 4 KiB database page. */
static void insert_at(Byte *dest, const Byte *src, uint32_t count, uint32_t pos,
                      const Byte *item, uint32_t width) {
    if (dest != src) memcpy(dest, src, pos * width);
    memmove(dest + (pos + 1) * width, src + pos * width, (count - pos) * width);
    memcpy(dest + pos * width, item, width);
}

bool tree_insert(Database *db, const TreePath *path, int32_t id,
                 uint32_t page, uint32_t slot, uint32_t *root) {
    Frame *left = tx_edit(db, path->leaf);
    if (!left) return false;
    Byte item[LEAF_WIDTH], scratch[PAGE_SIZE + LEAF_WIDTH];
    write_u32(item, (uint32_t)id);
    write_u32(item + 4, page);
    write_u32(item + 8, slot);
    uint32_t pos = path->slot;
    unsigned depth = path->depth;
    for (;;) {
        bool leaf = left->bytes[0] == PAGE_LEAF;
        uint32_t width = leaf ? LEAF_WIDTH : INNER_WIDTH;
        uint32_t count = count_of(left);
        Byte *entries = entry(left, 0, width);
        if (count < (leaf ? LEAF_CAP : INNER_CAP)) {
            insert_at(entries, entries, count, pos, item, width);
            set_count(left, count + 1);
            return true;
        }

        Frame *right = tx_new(db, left->bytes[0]);
        if (!right) return false;
        insert_at(scratch, entries, count, pos, item, width);
        uint32_t mid = (count + 1) / 2;
        Byte *separator = scratch + mid * width;
        uint32_t right_start = leaf ? mid : mid + 1;
        uint32_t right_count = count + 1 - right_start;
        memcpy(entries, scratch, mid * width);
        memcpy(entry(right, 0, width), scratch + right_start * width, right_count * width);
        set_count(left, mid);
        set_count(right, right_count);
        if (leaf) {
            set_link(right, link_of(left));
            set_link(left, right->id);
        } else {
            set_link(right, read_u32(separator + 4));
        }
        memcpy(item, separator, 4);
        write_u32(item + 4, right->id);
        if (depth == 0) {
            Frame *new_root = tx_new(db, PAGE_INNER);
            if (!new_root) return false;
            set_link(new_root, left->id);
            set_count(new_root, 1);
            memcpy(entry(new_root, 0, INNER_WIDTH), item, INNER_WIDTH);
            *root = new_root->id;
            return true;
        }
        depth--;
        pos = path->positions[depth];
        left = tx_edit(db, path->nodes[depth]);
        if (!left) return false;
    }
}

bool tree_walk(Database *db, RowVisitor visit, void *ctx, LookupStats *stats) {
    uint32_t page = db->root;
    Frame *f = NULL;
    for (unsigned depth = 0; depth <= TREE_DEPTH_LIMIT; depth++) {
        f = fetch_node(db, page, stats);
        if (!f) return false;
        if (f->bytes[0] == PAGE_LEAF) break;
        page = link_of(f);
        unpin(f);
        f = NULL;
    }
    if (!f) return fail(db, "invalid tree depth");
    uint64_t seen = 0;
    int32_t previous = 0;
    for (;;) {
        uint32_t n = count_of(f);
        if (f->bytes[0] != PAGE_LEAF || (!n && (db->rows || link_of(f))) || seen + n > db->rows) {
            unpin(f); return fail(db, "invalid B+ tree leaf chain");
        }
        for (uint32_t i = 0; i < n; i++) {
            Byte *p = entry(f, i, LEAF_WIDTH);
            int32_t key = read_key(p);
            if (seen && key <= previous) { unpin(f); return fail(db, "invalid leaf key order"); }
            Student row;
            if (!read_student(db, read_u32(p + 4), read_u32(p + 8), key, stats, &row)) {
                unpin(f); return false;
            }
            if (!visit(&row, ctx)) { unpin(f); return fail(db, "row output failed"); }
            previous = key;
            seen++;
        }
        page = link_of(f);
        unpin(f);
        if (!page) break;
        f = fetch_node(db, page, stats);
        if (!f) return false;
    }
    return seen == db->rows || fail(db, "index row count disagrees with table");
}

