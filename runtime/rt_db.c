/* rt_db.c — embedded persistent document store (WAL + snapshot compaction). */
#include "lyn_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct DbTable {
    LynRef ref;
    LynMap *rows; /* id(str) -> LynJson(doc) */
} DbTable;

struct LynDb {
    LynRef ref;
    char *path;
    FILE *wal;
    LynMap *tables; /* table name(str) -> DbTable*(ptr) */
    pthread_mutex_t lock;
    int64_t records;
};

static void table_drop(void *self) {
    DbTable *t = (DbTable *)self;
    lyn_release_(t->rows);
}

static DbTable *db_table(LynDb *db, const char *name, int create) {
    LynStr *k = lyn_str_new(name);
    LynValue v = lyn_map_get(db->tables, lyn_val_ptr(k));
    DbTable *t = v.tag == LYN_TAG_PTR ? (DbTable *)v.as.p : NULL;
    if (!t && create) {
        t = (DbTable *)lyn_obj_new(sizeof(DbTable), table_drop);
        t->rows = lyn_map_new(LYN_TAG_PTR, LYN_TAG_PTR);
        lyn_map_set(db->tables, lyn_val_ptr(k), lyn_val_ptr(t));
        lyn_release_(t);
    }
    lyn_release_(k);
    return t;
}

static int db_apply(LynDb *db, char op, const char *table, const char *id,
                    const char *json) {
    if (op != 'I' && op != 'U' && op != 'D') return 0;
    if (!table || !*table || !id || !*id) return 0;
    DbTable *t = db_table(db, table, op != 'D');
    if (!t) return op == 'D';
    LynStr *kid = lyn_str_new(id);
    if (op == 'D') {
        lyn_map_del(t->rows, lyn_val_ptr(kid));
        lyn_release_(kid);
        return 1;
    }
    LynStr *js = lyn_str_new(json);
    LynRes *r = lyn_json_decode(js);
    lyn_release_(js);
    int ok = 0;
    if (lyn_res_is_ok(r)) {
        LynJson *doc = (LynJson *)lyn_res_get(r).as.p;
        lyn_map_set(t->rows, lyn_val_ptr(kid), lyn_val_ptr(doc));
        ok = 1;
    }
    lyn_release_(r);
    lyn_release_(kid);
    return ok;
}

static void db_replay(LynDb *db) {
    if (!db->wal) return;
    fflush(db->wal);
    fseek(db->wal, 0, SEEK_SET);
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    off_t good_end = 0, pos = 0;
    while ((n = getline(&line, &cap, db->wal)) > 0) {
        pos += (off_t)n;
        if (n == 0 || line[n - 1] != '\n') break;
        ssize_t m = n;
        while (m > 0 && (line[m - 1] == '\n' || line[m - 1] == '\r')) line[--m] = 0;
        if (m < 5) break;
        char *p = line;
        char op = *p++;
        if (*p != '\t') break;
        p++;
        char *t1 = strchr(p, '\t');
        if (!t1) break;
        *t1 = 0;
        char *id = t1 + 1;
        char *t2 = strchr(id, '\t');
        if (!t2) break;
        *t2 = 0;
        const char *json = t2 + 1;
        if (!db_apply(db, op, p, id, json)) break;
        db->records++;
        good_end = pos;
    }
    if (good_end < pos) {
        fflush(db->wal);
        if (ftruncate(fileno(db->wal), good_end) != 0) {
            /* keep the file readable even if truncation is unavailable */
        }
    }
    free(line);
    fseek(db->wal, 0, SEEK_END);
}

static void db_compact(LynDb *db) {
    if (!db->path) return;
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s.tmp", db->path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int64_t i = 0; i < db->tables->cap; i++) {
        if (db->tables->entries[i].state != 1) continue;
        LynStr *tname = (LynStr *)db->tables->entries[i].key.as.p;
        DbTable *t = (DbTable *)db->tables->entries[i].val.as.p;
        for (int64_t k = 0; k < t->rows->cap; k++) {
            if (t->rows->entries[k].state != 1) continue;
            LynStr *id = (LynStr *)t->rows->entries[k].key.as.p;
            LynJson *doc = (LynJson *)t->rows->entries[k].val.as.p;
            LynStr *js = lyn_json_encode(doc);
            fprintf(f, "I\t%s\t%s\t%s\n", tname->data, id->data, js->data);
            lyn_release_(js);
        }
    }
    fclose(f);
    if (db->wal) fclose(db->wal);
    if (rename(tmp, db->path) != 0) {
        remove(tmp);
    }
    db->wal = fopen(db->path, "a");
    db->records = 0;
}

static void db_drop(void *self) {
    LynDb *db = (LynDb *)self;
    if (db->wal) {
        fclose(db->wal);
        db->wal = NULL;
    }
    lyn_release_(db->tables);
    free(db->path);
    pthread_mutex_destroy(&db->lock);
}

LynDb *lyn_db_open(const char *path) {
    LynDb *db = (LynDb *)lyn_obj_new(sizeof(LynDb), db_drop);
    db->tables = lyn_map_new(LYN_TAG_PTR, LYN_TAG_PTR);
    pthread_mutex_init(&db->lock, NULL);
    db->path = strdup(path);
    db->wal = fopen(path, "a+");
    if (!db->wal) {
        lyn_release_(db->tables);
        db->tables = NULL;
        free(db->path);
        db->path = NULL;
        pthread_mutex_destroy(&db->lock);
        free(db);
        return NULL;
    }
    db_replay(db);
    return db;
}

static void db_append(LynDb *db, char op, const char *table, const char *id,
                      const char *json) {
    if (!db->wal) return;
    if (op == 'D') fprintf(db->wal, "D\t%s\t%s\t{}\n", table, id);
    else fprintf(db->wal, "%c\t%s\t%s\t%s\n", op, table, id, json);
    fflush(db->wal);
    fsync(fileno(db->wal));
    db->records++;
    if (db->records > 20000) db_compact(db);
}

LynStr *lyn_db_insert(LynDb *db, const char *table, LynJson *doc) {
    if (!db) return lyn_str_empty();
    pthread_mutex_lock(&db->lock);
    LynStr *id = lyn_uuid();
    if (doc && doc->kind == 6) {
        LynStr *k = lyn_str_new("id");
        lyn_json_set_str(doc, k, id);
        lyn_release_(k);
    }
    LynStr *js = lyn_json_encode(doc);
    db_append(db, 'I', table, id->data, js->data);
    db_apply(db, 'I', table, id->data, js->data);
    lyn_release_(js);
    pthread_mutex_unlock(&db->lock);
    return id;
}

LynJson *lyn_db_get(LynDb *db, const char *table, const char *id) {
    if (!db) return NULL;
    pthread_mutex_lock(&db->lock);
    DbTable *t = db_table(db, table, 0);
    LynJson *doc = NULL;
    if (t) {
        LynStr *k = lyn_str_new(id ? id : "");
        LynValue v = lyn_map_get(t->rows, lyn_val_ptr(k));
        if (v.tag == LYN_TAG_PTR) doc = LYN_RETAIN((LynJson *)v.as.p);
        lyn_release_(k);
    }
    pthread_mutex_unlock(&db->lock);
    return doc;
}

LynList *lyn_db_all(LynDb *db, const char *table) {
    LynList *out = lyn_list_new(LYN_TAG_PTR);
    if (!db) return out;
    pthread_mutex_lock(&db->lock);
    DbTable *t = db_table(db, table, 0);
    if (t)
        for (int64_t i = 0; i < t->rows->cap; i++)
            if (t->rows->entries[i].state == 1)
                lyn_list_push(out, t->rows->entries[i].val);
    pthread_mutex_unlock(&db->lock);
    return out;
}

bool lyn_db_update(LynDb *db, const char *table, const char *id, LynJson *doc) {
    if (!db || !doc) return false;
    pthread_mutex_lock(&db->lock);
    DbTable *t = db_table(db, table, 0);
    bool exists = false;
    if (t) {
        LynStr *k = lyn_str_new(id ? id : "");
        exists = lyn_map_has(t->rows, lyn_val_ptr(k));
        lyn_release_(k);
    }
    if (!exists) {
        pthread_mutex_unlock(&db->lock);
        return false;
    }
    if (doc->kind == 6) {
        LynStr *k = lyn_str_new("id");
        LynStr *idv = lyn_str_new(id ? id : "");
        lyn_json_set_str(doc, k, idv);
        lyn_release_(k);
        lyn_release_(idv);
    }
    LynStr *js = lyn_json_encode(doc);
    db_append(db, 'U', table, id, js->data);
    db_apply(db, 'U', table, id, js->data);
    lyn_release_(js);
    pthread_mutex_unlock(&db->lock);
    return true;
}

bool lyn_db_delete(LynDb *db, const char *table, const char *id) {
    if (!db) return false;
    pthread_mutex_lock(&db->lock);
    DbTable *t = db_table(db, table, 0);
    bool existed = false;
    if (t) {
        LynStr *k = lyn_str_new(id ? id : "");
        existed = lyn_map_del(t->rows, lyn_val_ptr(k));
        lyn_release_(k);
    }
    if (existed) db_append(db, 'D', table, id, "{}");
    pthread_mutex_unlock(&db->lock);
    return existed;
}

LynJson *lyn_db_find(LynDb *db, const char *table, const char *field,
                     const char *value) {
    if (!db) return NULL;
    pthread_mutex_lock(&db->lock);
    DbTable *t = db_table(db, table, 0);
    LynJson *found = NULL;
    if (t) {
        for (int64_t i = 0; i < t->rows->cap && !found; i++) {
            if (t->rows->entries[i].state != 1) continue;
            LynJson *doc = (LynJson *)t->rows->entries[i].val.as.p;
            LynJson *fv = lyn_json_path(doc, field);
            if (!fv) continue;
            LynStr *s = lyn_json_to_str(fv);
            if (strcmp(s->data, value) == 0) found = LYN_RETAIN(doc);
            lyn_release_(s);
        }
    }
    pthread_mutex_unlock(&db->lock);
    return found;
}

int64_t lyn_db_count(LynDb *db, const char *table) {
    if (!db) return 0;
    pthread_mutex_lock(&db->lock);
    DbTable *t = db_table(db, table, 0);
    int64_t n = t ? t->rows->len : 0;
    pthread_mutex_unlock(&db->lock);
    return n;
}

void lyn_db_flush(LynDb *db) {
    if (db && db->wal) fflush(db->wal);
}

void lyn_db_close(LynDb *db) {
    if (!db) return;
    pthread_mutex_lock(&db->lock);
    db_compact(db);
    pthread_mutex_unlock(&db->lock);
}
