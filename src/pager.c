#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#endif
#include "internal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#ifdef _WIN32
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#define seek64 _fseeki64
#define tell64 _ftelli64
#else
#include <unistd.h>
#include <sys/file.h>
#define seek64 fseeko
#define tell64 ftello
#endif

static FILE *open_exclusive(const char *path) {
#ifdef _WIN32
    int fd = _sopen(path, _O_BINARY | _O_RDWR | _O_CREAT, _SH_DENYRW, _S_IREAD | _S_IWRITE);
    if (fd == -1) return NULL;
    FILE *file = _fdopen(fd, "r+b");
    if (!file) _close(fd);
#else
    int fd = open(path, O_RDWR | O_CREAT, 0666);
    if (fd == -1) return NULL;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) { close(fd); return NULL; }
    FILE *file = fdopen(fd, "r+b");
    if (!file) close(fd);
#endif
    return file;
}

bool fail(Database *db, const char *reason) {
    snprintf(db->error, sizeof(db->error), "%s", reason);
    return false;
}

const char *db_error(const Database *db) { return db->error; }

static bool io_error(Database *db, const char *operation) {
    snprintf(db->error, sizeof(db->error), "%s: %s", operation, strerror(errno));
    db->io_failed = true;
    return false;
}

static bool write_page(Database *db, uint32_t id, const Byte *data) {
    if (seek64(db->file, (int64_t)id * PAGE_SIZE, SEEK_SET) ||
        fwrite(data, 1, PAGE_SIZE, db->file) != PAGE_SIZE)
        return io_error(db, "writing database page");
    return true;
}

static Frame *take_frame(Database *db) {
    Frame *candidate = NULL;
    for (unsigned i = 0; i < CACHE_SIZE; i++) {
        Frame *f = &db->cache[i];
        if (!f->valid) { candidate = f; break; }
        if (!f->pins && (!candidate || f->used < candidate->used)) candidate = f;
    }
    if (!candidate) { fail(db, "page cache has no available frame"); return NULL; }
    if (candidate->dirty && !write_page(db, candidate->id, candidate->bytes)) return NULL;
    candidate->dirty = false;
    candidate->valid = false;
    return candidate;
}

static Frame *pin(Database *db, Frame *f, uint32_t id) {
    f->id = id;
    f->valid = true;
    f->pins++;
    f->used = ++db->tick;
    return f;
}

Frame *fetch(Database *db, uint32_t id, LookupStats *stats) {
    if (db->io_failed) return NULL;
    if (id >= db->pages) { fail(db, "invalid page reference"); return NULL; }
    if (stats) stats->page_visits++;
    for (unsigned i = 0; i < CACHE_SIZE; i++) {
        Frame *f = &db->cache[i];
        if (f->valid && f->id == id) return pin(db, f, id);
    }
    Frame *f = take_frame(db);
    if (!f) return NULL;
    if (seek64(db->file, (int64_t)id * PAGE_SIZE, SEEK_SET) ||
        fread(f->bytes, 1, PAGE_SIZE, db->file) != PAGE_SIZE) {
        io_error(db, "reading database page");
        return NULL;
    }
    return pin(db, f, id);
}

static const Byte magic[8] = { 'M','I','N','I','D','B','1',0 };
/* Page zero never enters the cache. Mark the file before allowing dirty eviction. */
static bool header(Database *db, bool dirty) {
    Byte page[PAGE_SIZE] = {0};
    memcpy(page, magic, sizeof(magic));
    write_u32(page + 8, 1);
    write_u32(page + 12, PAGE_SIZE);
    page[16] = dirty;
    if (!write_page(db, 0, page)) return false;
    return fflush(db->file) == 0 || io_error(db, "flushing header");
}

Database *db_open(const char *path, char error[DB_ERROR_SIZE]) {
    Database *db = calloc(1, sizeof(*db));
    if (!db) { snprintf(error, DB_ERROR_SIZE, "out of memory"); return NULL; }
    db->file = open_exclusive(path);
    if (!db->file) { io_error(db, "opening or locking database"); goto bad; }
    setvbuf(db->file, NULL, _IONBF, 0);
    if (seek64(db->file, 0, SEEK_END)) { io_error(db, "seeking database"); goto bad; }
    int64_t length = tell64(db->file);
    if (length < 0) { io_error(db, "reading database size"); goto bad; }
    if (length == 0) {
        Byte table[PAGE_SIZE] = { PAGE_TABLE };
        if (!header(db, true) || !write_page(db, 1, table) || !header(db, false)) goto bad;
        db->pages = 2;
        return db;
    }
    if (length < 2 * (int64_t)PAGE_SIZE || length % PAGE_SIZE || length / PAGE_SIZE > UINT32_MAX) {
        fail(db, "invalid database file length"); goto bad;
    }
    db->pages = (uint32_t)(length / PAGE_SIZE);
    Byte h[17];
    if (seek64(db->file, 0, SEEK_SET) || fread(h, 1, sizeof(h), db->file) != sizeof(h)) {
        io_error(db, "reading file header"); goto bad;
    }
    if (memcmp(h, magic, sizeof(magic)) || read_u32(h + 8) != 1 || read_u32(h + 12) != PAGE_SIZE) {
        fail(db, "unrecognized database format or version"); goto bad;
    }
    if (h[16]) { fail(db, "database was not closed cleanly; restore a clean copy"); goto bad; }
    Frame *t = fetch(db, 1, NULL);
    if (!t) goto bad;
    db->created = t->bytes[1] == 1;
    db->root = read_u32(t->bytes + 4);
    db->first = read_u32(t->bytes + 8);
    db->last = read_u32(t->bytes + 12);
    db->rows = read_u32(t->bytes + 16);
    bool valid = t->bytes[0] == PAGE_TABLE && t->bytes[1] <= 1 &&
        (db->created ? db->root >= 2 && db->root < db->pages : db->root == 0 && db->rows == 0) &&
        (db->rows ? db->first >= 2 && db->first < db->pages &&
                    db->last >= 2 && db->last < db->pages : !db->first && !db->last);
    unpin(t);
    if (!valid) { fail(db, "invalid table metadata"); goto bad; }
    return db;
bad:
    snprintf(error, DB_ERROR_SIZE, "%s", db->error);
    if (db->file) fclose(db->file);
    free(db);
    return NULL;
}

bool tx_begin(Database *db) {
    if (db->io_failed) return false;
    if (!db->writing && !header(db, true)) return false;
    db->writing = true;
    db->start_pages = db->pages;
    db->changed = 0;
    return true;
}

Frame *tx_edit(Database *db, uint32_t id) {
    for (unsigned i = 0; i < db->changed; i++)
        if (db->changes[i].frame->id == id) return db->changes[i].frame;
    if (db->changed == TX_LIMIT) { fail(db, "statement exceeds page budget"); return NULL; }
    Frame *f = fetch(db, id, NULL);
    if (!f) return NULL;
    Change *change = &db->changes[db->changed++];
    change->frame = f;
    change->dirty = f->dirty;
    memcpy(change->before, f->bytes, PAGE_SIZE);
    return f;
}

Frame *tx_new(Database *db, Byte kind) {
    if (db->pages == UINT32_MAX || db->changed == TX_LIMIT) {
        fail(db, "database or statement page limit reached"); return NULL;
    }
    Frame *f = take_frame(db);
    if (!f) return NULL;
    pin(db, f, db->pages++);
    memset(f->bytes, 0, PAGE_SIZE);
    f->bytes[0] = kind;
    db->changes[db->changed++].frame = f;
    return f;
}

void tx_end(Database *db, bool commit) {
    for (unsigned i = 0; i < db->changed; i++) {
        Change *change = &db->changes[i];
        Frame *f = change->frame;
        if (commit) f->dirty = true;
        else if (f->id >= db->start_pages) { f->valid = false; f->dirty = false; }
        else { memcpy(f->bytes, change->before, PAGE_SIZE); f->dirty = change->dirty; }
        unpin(f);
    }
    if (!commit) db->pages = db->start_pages;
    db->changed = 0;
}

bool db_close(Database *db, char error[DB_ERROR_SIZE]) {
    bool ok = !db->io_failed;
    if (ok && db->writing) {
        for (unsigned i = 0; i < CACHE_SIZE && ok; i++) {
            Frame *f = &db->cache[i];
            if (f->dirty) ok = write_page(db, f->id, f->bytes);
        }
        if (ok) ok = header(db, false);
    }
    if (fclose(db->file) != 0 && ok) ok = io_error(db, "closing database");
    if (!ok) snprintf(error, DB_ERROR_SIZE, "%s", db->error);
    free(db);
    return ok;
}

