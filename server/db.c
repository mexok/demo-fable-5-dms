#include "dms.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

sqlite3 *DB = NULL;

static const char *SCHEMA =
"PRAGMA foreign_keys=ON;"
"CREATE TABLE IF NOT EXISTS users("
"  id INTEGER PRIMARY KEY,"
"  username TEXT UNIQUE NOT NULL,"
"  pw_salt TEXT NOT NULL,"
"  pw_hash TEXT NOT NULL,"
"  is_admin INTEGER NOT NULL DEFAULT 0,"
"  is_editor INTEGER NOT NULL DEFAULT 0);"
"CREATE TABLE IF NOT EXISTS ugroups("
"  id INTEGER PRIMARY KEY,"
"  name TEXT UNIQUE NOT NULL);"
"CREATE TABLE IF NOT EXISTS user_groups("
"  user_id INTEGER NOT NULL,"
"  group_id INTEGER NOT NULL,"
"  UNIQUE(user_id, group_id));"
"CREATE TABLE IF NOT EXISTS classes("
"  id INTEGER PRIMARY KEY,"
"  name TEXT UNIQUE NOT NULL,"
"  parent_id INTEGER REFERENCES classes(id),"
"  description TEXT,"
"  created_by INTEGER,"
"  created_at TEXT NOT NULL DEFAULT (datetime('now')));"
"CREATE TABLE IF NOT EXISTS class_attrs("
"  id INTEGER PRIMARY KEY,"
"  class_id INTEGER NOT NULL,"
"  name TEXT NOT NULL,"
"  type TEXT NOT NULL DEFAULT 'text',"
"  required INTEGER NOT NULL DEFAULT 0,"
"  min_val TEXT,"
"  max_val TEXT,"
"  enum_values TEXT NOT NULL DEFAULT '[]',"
"  UNIQUE(class_id, name));"
"CREATE TABLE IF NOT EXISTS class_perms("
"  id INTEGER PRIMARY KEY,"
"  class_id INTEGER NOT NULL,"
"  user_id INTEGER,"
"  group_id INTEGER);"
"CREATE TABLE IF NOT EXISTS workflows("
"  id INTEGER PRIMARY KEY,"
"  name TEXT UNIQUE NOT NULL,"
"  script TEXT NOT NULL,"
"  class_name TEXT NOT NULL DEFAULT '',"
"  created_by INTEGER,"
"  created_at TEXT NOT NULL DEFAULT (datetime('now')));"
"CREATE TABLE IF NOT EXISTS documents("
"  id INTEGER PRIMARY KEY,"
"  class_id INTEGER NOT NULL,"
"  title TEXT NOT NULL,"
"  created_by INTEGER,"
"  created_at TEXT NOT NULL DEFAULT (datetime('now')));"
"CREATE TABLE IF NOT EXISTS doc_attrs("
"  document_id INTEGER NOT NULL,"
"  attr_id INTEGER NOT NULL,"
"  value TEXT,"
"  UNIQUE(document_id, attr_id));"
"CREATE TABLE IF NOT EXISTS doc_versions("
"  id INTEGER PRIMARY KEY,"
"  document_id INTEGER NOT NULL,"
"  version INTEGER NOT NULL,"
"  filename TEXT NOT NULL,"
"  path TEXT NOT NULL,"
"  size INTEGER NOT NULL DEFAULT 0,"
"  uploaded_by INTEGER,"
"  uploaded_at TEXT NOT NULL DEFAULT (datetime('now')),"
"  UNIQUE(document_id, version));"
"CREATE TABLE IF NOT EXISTS wf_instances("
"  id INTEGER PRIMARY KEY,"
"  document_id INTEGER NOT NULL,"
"  workflow_id INTEGER,"
"  name TEXT NOT NULL,"
"  status TEXT NOT NULL DEFAULT 'active',"
"  started_by INTEGER,"
"  started_at TEXT NOT NULL DEFAULT (datetime('now')));"
"CREATE TABLE IF NOT EXISTS wf_steps("
"  id INTEGER PRIMARY KEY,"
"  instance_id INTEGER NOT NULL,"
"  idx INTEGER NOT NULL,"
"  name TEXT NOT NULL,"
"  group_name TEXT NOT NULL,"
"  description TEXT,"
"  requires_link INTEGER NOT NULL DEFAULT 0,"
"  linked_document_id INTEGER,"
"  status TEXT NOT NULL DEFAULT 'pending',"
"  completed_by INTEGER,"
"  completed_at TEXT);"
"CREATE TABLE IF NOT EXISTS doc_links("
"  id INTEGER PRIMARY KEY,"
"  document_id INTEGER NOT NULL,"
"  linked_document_id INTEGER NOT NULL,"
"  created_by INTEGER,"
"  created_at TEXT NOT NULL DEFAULT (datetime('now')),"
"  UNIQUE(document_id, linked_document_id));"
"CREATE TABLE IF NOT EXISTS subscriptions("
"  user_id INTEGER NOT NULL,"
"  class_id INTEGER NOT NULL,"
"  UNIQUE(user_id, class_id));"
"CREATE TABLE IF NOT EXISTS notifications("
"  id INTEGER PRIMARY KEY,"
"  user_id INTEGER NOT NULL,"
"  message TEXT NOT NULL,"
"  document_id INTEGER,"
"  created_at TEXT NOT NULL DEFAULT (datetime('now')),"
"  read INTEGER NOT NULL DEFAULT 0);"
"CREATE TABLE IF NOT EXISTS sessions("
"  token TEXT PRIMARY KEY,"
"  user_id INTEGER NOT NULL,"
"  created_at TEXT NOT NULL DEFAULT (datetime('now')));"
/* extracted text of stored file versions, for content search */
"CREATE TABLE IF NOT EXISTS doc_content("
"  version_id INTEGER PRIMARY KEY,"
"  document_id INTEGER NOT NULL,"
"  version INTEGER NOT NULL DEFAULT 1,"
"  content TEXT NOT NULL DEFAULT '');"
/* per-group AND per-user (private) folder hierarchies for documents;
 * exactly one of group_id/user_id is set per folder */
"CREATE TABLE IF NOT EXISTS folders("
"  id INTEGER PRIMARY KEY,"
"  group_id INTEGER REFERENCES ugroups(id),"
"  user_id INTEGER REFERENCES users(id),"
"  parent_id INTEGER REFERENCES folders(id),"
"  name TEXT NOT NULL);"
"CREATE TABLE IF NOT EXISTS doc_folders("
"  document_id INTEGER NOT NULL,"
"  folder_id INTEGER NOT NULL,"
"  UNIQUE(document_id, folder_id));"
/* document classes can pin new documents to a folder per group or per user
 * (NULLs are distinct in SQLite unique indexes, so group and user targets
 * can coexist and several users can each have their own personal default) */
"CREATE TABLE IF NOT EXISTS class_folders("
"  class_id INTEGER NOT NULL,"
"  group_id INTEGER,"
"  user_id INTEGER,"
"  folder_id INTEGER NOT NULL,"
"  UNIQUE(class_id, group_id),"
"  UNIQUE(class_id, user_id));"
/* saved document filters, hierarchical, personal or per group */
"CREATE TABLE IF NOT EXISTS filters("
"  id INTEGER PRIMARY KEY,"
"  name TEXT NOT NULL,"
"  group_id INTEGER,"          /* NULL = personal filter of owner_id */
"  owner_id INTEGER,"
"  parent_id INTEGER REFERENCES filters(id),"
"  is_folder INTEGER NOT NULL DEFAULT 0,"
"  position INTEGER NOT NULL DEFAULT 0,"
"  definition TEXT NOT NULL DEFAULT '{}',"
"  created_by INTEGER,"
"  created_at TEXT NOT NULL DEFAULT (datetime('now')));"
/* who may edit a group's filters — separate from group membership */
"CREATE TABLE IF NOT EXISTS filter_editors("
"  group_id INTEGER NOT NULL,"
"  user_id INTEGER NOT NULL,"
"  UNIQUE(group_id, user_id));"
/* per-user settings, e.g. keyboard shortcut overrides (JSON object) */
"CREATE TABLE IF NOT EXISTS user_settings("
"  user_id INTEGER PRIMARY KEY,"
"  shortcuts TEXT NOT NULL DEFAULT '{}');";

static void db_bind(sqlite3_stmt *st, const char *fmt, va_list ap)
{
    if (!fmt) return;
    for (int i = 0; fmt[i]; i++) {
        if (fmt[i] == 'i') {
            sqlite3_bind_int64(st, i + 1, va_arg(ap, long));
        } else if (fmt[i] == 's') {
            const char *s = va_arg(ap, const char *);
            if (s) sqlite3_bind_text(st, i + 1, s, -1, SQLITE_TRANSIENT);
            else   sqlite3_bind_null(st, i + 1);
        }
    }
}

sqlite3_stmt *dbq(const char *sql, const char *fmt, ...)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(DB, sql, -1, &st, NULL) != SQLITE_OK) {
        fprintf(stderr, "sql error: %s\n  in: %s\n", sqlite3_errmsg(DB), sql);
        return NULL;
    }
    va_list ap;
    va_start(ap, fmt);
    db_bind(st, fmt, ap);
    va_end(ap);
    return st;
}

long db_scalar(long def, const char *sql, const char *fmt, ...)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(DB, sql, -1, &st, NULL) != SQLITE_OK) {
        fprintf(stderr, "sql error: %s\n  in: %s\n", sqlite3_errmsg(DB), sql);
        return def;
    }
    va_list ap;
    va_start(ap, fmt);
    db_bind(st, fmt, ap);
    va_end(ap);
    long r = def;
    if (sqlite3_step(st) == SQLITE_ROW)
        r = (long)sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return r;
}

char *db_scalar_str(const char *sql, const char *fmt, ...)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(DB, sql, -1, &st, NULL) != SQLITE_OK) return NULL;
    va_list ap;
    va_start(ap, fmt);
    db_bind(st, fmt, ap);
    va_end(ap);
    char *r = NULL;
    if (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char *s = sqlite3_column_text(st, 0);
        if (s) r = strdup((const char *)s);
    }
    sqlite3_finalize(st);
    return r;
}

int db_run(const char *sql, const char *fmt, ...)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(DB, sql, -1, &st, NULL) != SQLITE_OK) {
        fprintf(stderr, "sql error: %s\n  in: %s\n", sqlite3_errmsg(DB), sql);
        return -1;
    }
    va_list ap;
    va_start(ap, fmt);
    db_bind(st, fmt, ap);
    va_end(ap);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        fprintf(stderr, "sql step error: %s\n  in: %s\n", sqlite3_errmsg(DB), sql);
        return -1;
    }
    return sqlite3_changes(DB);
}

/* upgrade databases created by earlier versions of the schema */
static void db_migrate(void)
{
    /* wf_steps: link-step columns */
    if (!db_scalar(0, "SELECT COUNT(*) FROM pragma_table_info('wf_steps')"
                      " WHERE name='requires_link'", NULL)) {
        db_run("ALTER TABLE wf_steps ADD COLUMN requires_link INTEGER NOT NULL DEFAULT 0", NULL);
        db_run("ALTER TABLE wf_steps ADD COLUMN linked_document_id INTEGER", NULL);
    }

    /* wf_steps: parallel stages + BPM loop-back */
    if (!db_scalar(0, "SELECT COUNT(*) FROM pragma_table_info('wf_steps')"
                      " WHERE name='stage'", NULL)) {
        db_run("ALTER TABLE wf_steps ADD COLUMN stage INTEGER NOT NULL DEFAULT 0", NULL);
        db_run("ALTER TABLE wf_steps ADD COLUMN back_to TEXT NOT NULL DEFAULT ''", NULL);
        db_run("UPDATE wf_steps SET stage=idx", NULL); /* old workflows were sequential */
    }

    /* user_groups: read/write access to the group's folder hierarchy */
    if (!db_scalar(0, "SELECT COUNT(*) FROM pragma_table_info('user_groups')"
                      " WHERE name='access'", NULL))
        db_run("ALTER TABLE user_groups ADD COLUMN access TEXT NOT NULL DEFAULT 'write'", NULL);

    /* class_attrs: enum / numeric-range attribute types */
    if (!db_scalar(0, "SELECT COUNT(*) FROM pragma_table_info('class_attrs')"
                      " WHERE name='min_val'", NULL)) {
        db_run("ALTER TABLE class_attrs ADD COLUMN min_val TEXT", NULL);
        db_run("ALTER TABLE class_attrs ADD COLUMN max_val TEXT", NULL);
        db_run("ALTER TABLE class_attrs ADD COLUMN enum_values TEXT NOT NULL DEFAULT '[]'", NULL);
        /* the old generic 'number' type becomes the more specific 'float' */
        db_run("UPDATE class_attrs SET type='float' WHERE type='number'", NULL);
    }

    /* folders/class_folders: rebuilt to also support private per-user
     * hierarchies alongside group hierarchies (group_id/user_id nullable) */
    if (!db_scalar(0, "SELECT COUNT(*) FROM pragma_table_info('folders')"
                      " WHERE name='user_id'", NULL)) {
        db_run("CREATE TABLE folders_new("
               "  id INTEGER PRIMARY KEY,"
               "  group_id INTEGER REFERENCES ugroups(id),"
               "  user_id INTEGER REFERENCES users(id),"
               "  parent_id INTEGER REFERENCES folders_new(id),"
               "  name TEXT NOT NULL)", NULL);
        db_run("INSERT INTO folders_new(id,group_id,user_id,parent_id,name)"
               " SELECT id,group_id,NULL,parent_id,name FROM folders", NULL);
        db_run("DROP TABLE folders", NULL);
        db_run("ALTER TABLE folders_new RENAME TO folders", NULL);

        db_run("CREATE TABLE class_folders_new("
               "  class_id INTEGER NOT NULL,"
               "  group_id INTEGER,"
               "  user_id INTEGER,"
               "  folder_id INTEGER NOT NULL,"
               "  UNIQUE(class_id,group_id),"
               "  UNIQUE(class_id,user_id))", NULL);
        db_run("INSERT INTO class_folders_new(class_id,group_id,user_id,folder_id)"
               " SELECT class_id,group_id,NULL,folder_id FROM class_folders", NULL);
        db_run("DROP TABLE class_folders", NULL);
        db_run("ALTER TABLE class_folders_new RENAME TO class_folders", NULL);
        printf("Migrated folders to support private per-user hierarchies\n");
    }

    /* workflows used to live on document classes (class_workflows); move them
     * into the standalone workflows table with an explicit class binding. */
    if (!db_scalar(0, "SELECT COUNT(*) FROM sqlite_master"
                      " WHERE type='table' AND name='class_workflows'", NULL))
        return;
    sqlite3_stmt *st = dbq(
        "SELECT w.id,w.name,w.script,c.name FROM class_workflows w"
        " JOIN classes c ON c.id=w.class_id", NULL);
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        long old_id = (long)sqlite3_column_int64(st, 0);
        const char *wname = (const char *)sqlite3_column_text(st, 1);
        const char *script = (const char *)sqlite3_column_text(st, 2);
        const char *cname = (const char *)sqlite3_column_text(st, 3);
        char name[256];
        snprintf(name, sizeof name, "%s", wname ? wname : "workflow");
        if (db_scalar(0, "SELECT COUNT(*) FROM workflows WHERE name=?", "s", name))
            snprintf(name, sizeof name, "%s (%s)", wname, cname ? cname : "?");
        for (int i = 2; db_scalar(0, "SELECT COUNT(*) FROM workflows WHERE name=?", "s", name); i++)
            snprintf(name, sizeof name, "%s (%s) %d", wname, cname ? cname : "?", i);
        sbuf ns;
        sb_init(&ns);
        sb_printf(&ns, "class \"%s\"\n%s", cname ? cname : "", script ? script : "");
        db_run("INSERT INTO workflows(name,script,class_name) VALUES(?,?,?)",
               "sss", name, ns.data, cname);
        sb_free(&ns);
        long new_id = (long)sqlite3_last_insert_rowid(DB);
        /* re-point instances; negative marker avoids old/new id collisions */
        db_run("UPDATE wf_instances SET workflow_id=? WHERE workflow_id=?",
               "ii", -new_id, old_id);
    }
    if (st) sqlite3_finalize(st);
    db_run("UPDATE wf_instances SET workflow_id=-workflow_id WHERE workflow_id<0", NULL);
    db_run("DROP TABLE class_workflows", NULL);
    printf("Migrated class workflows to standalone workflows\n");
}

/* column text safe for NULL */
const char *ctext(sqlite3_stmt *st, int col)
{
    const char *s = (const char *)sqlite3_column_text(st, col);
    return s ? s : "";
}

int db_init(const char *path)
{
    if (sqlite3_open(path, &DB) != SQLITE_OK) {
        fprintf(stderr, "cannot open db %s: %s\n", path, sqlite3_errmsg(DB));
        return -1;
    }
    char *err = NULL;
    if (sqlite3_exec(DB, SCHEMA, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "schema error: %s\n", err ? err : "?");
        sqlite3_free(err);
        return -1;
    }
    db_migrate();
    /* seed initial admin account */
    if (db_scalar(0, "SELECT COUNT(*) FROM users", NULL) == 0) {
        char salt[33], hash[65];
        rand_hex(salt, 16);
        char buf[256];
        snprintf(buf, sizeof buf, "%s%s", salt, "admin");
        sha256_hex(buf, strlen(buf), hash);
        db_run("INSERT INTO users(username,pw_salt,pw_hash,is_admin,is_editor)"
               " VALUES('admin',?,?,1,1)", "ss", salt, hash);
        printf("Seeded initial account:  username 'admin'  password 'admin'\n");
    }
    return 0;
}
