#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- user JSON helper ---------------- */

void append_user_json(sbuf *b, long uid)
{
    sqlite3_stmt *st = dbq(
        "SELECT id,username,is_admin,is_editor FROM users WHERE id=?", "i", uid);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        sb_puts(b, "null");
        return;
    }
    sb_printf(b, "{\"id\":%lld,\"username\":", sqlite3_column_int64(st, 0));
    sb_jstr(b, ctext(st, 1));
    sb_printf(b, ",\"is_admin\":%s,\"is_editor\":%s,\"groups\":[",
              sqlite3_column_int(st, 2) ? "true" : "false",
              sqlite3_column_int(st, 3) ? "true" : "false");
    sqlite3_finalize(st);
    sqlite3_stmt *gs = dbq(
        "SELECT g.id,g.name,IFNULL(ug.access,'write') FROM ugroups g"
        " JOIN user_groups ug ON ug.group_id=g.id"
        " WHERE ug.user_id=? ORDER BY g.name", "i", uid);
    int first = 1;
    if (gs) {
        while (sqlite3_step(gs) == SQLITE_ROW) {
            if (!first) sb_puts(b, ",");
            first = 0;
            sb_printf(b, "{\"id\":%lld,\"name\":", sqlite3_column_int64(gs, 0));
            sb_jstr(b, ctext(gs, 1));
            sb_puts(b, ",\"access\":");
            sb_jstr(b, ctext(gs, 2));
            sb_puts(b, "}");
        }
        sqlite3_finalize(gs);
    }
    sb_puts(b, "],\"filter_editor_group_ids\":[");
    sqlite3_stmt *fs = dbq("SELECT group_id FROM filter_editors WHERE user_id=?"
                           " ORDER BY group_id", "i", uid);
    first = 1;
    if (fs) {
        while (sqlite3_step(fs) == SQLITE_ROW) {
            if (!first) sb_puts(b, ",");
            first = 0;
            sb_printf(b, "%lld", sqlite3_column_int64(fs, 0));
        }
        sqlite3_finalize(fs);
    }
    sb_puts(b, "]}");
}

/* ---------------- per-user settings (keyboard shortcut overrides) ---------------- */

void h_shortcuts_get(int fd, user_t *u)
{
    char *s = db_scalar_str("SELECT shortcuts FROM user_settings WHERE user_id=?", "i", u->id);
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "{\"shortcuts\":");
    sb_puts(&out, s && s[0] ? s : "{}");
    sb_puts(&out, "}");
    free(s);
    http_send_json(fd, 200, &out);
}

void h_shortcuts_save(http_req *r, int fd, user_t *u)
{
    jnode *b = jparse(r->body, r->body_len);
    jnode *sc = jget(b, "shortcuts");
    if (!sc || sc->type != J_OBJ) {
        jfree(b);
        http_err(fd, 400, "a \"shortcuts\" object is required");
        return;
    }
    sbuf j;
    sb_init(&j);
    sb_puts(&j, "{");
    for (int i = 0; i < sc->n; i++) {
        if (i) sb_puts(&j, ",");
        sb_jstr(&j, sc->keys[i]);
        sb_puts(&j, ":");
        sb_jstr(&j, jstr(sc->items[i], ""));
    }
    sb_puts(&j, "}");
    jfree(b);
    db_run("INSERT INTO user_settings(user_id,shortcuts) VALUES(?,?)"
           " ON CONFLICT(user_id) DO UPDATE SET shortcuts=excluded.shortcuts", "is", u->id, j.data);
    sb_free(&j);
    http_json(fd, 200, "{\"ok\":true}");
}

/* ---------------- users & groups ---------------- */

void h_users_list(int fd)
{
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "[");
    sqlite3_stmt *st = dbq("SELECT id FROM users ORDER BY username", NULL);
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        append_user_json(&out, (long)sqlite3_column_int64(st, 0));
    }
    if (st) sqlite3_finalize(st);
    sb_puts(&out, "]");
    http_send_json(fd, 200, &out);
}

/* entries are group ids, or {id, access:"read"|"write"} objects */
static void set_user_groups(long uid, jnode *group_ids)
{
    db_run("DELETE FROM user_groups WHERE user_id=?", "i", uid);
    if (!group_ids || group_ids->type != J_ARR) return;
    for (int i = 0; i < group_ids->n; i++) {
        jnode *it = group_ids->items[i];
        long gid;
        const char *access = "write";
        if (it && it->type == J_OBJ) {
            gid = jlong(jget(it, "id"), 0);
            access = jstr(jget(it, "access"), "write");
        } else {
            gid = jlong(it, 0);
        }
        if (strcmp(access, "read")) access = "write";
        if (gid > 0)
            db_run("INSERT OR IGNORE INTO user_groups(user_id,group_id,access) VALUES(?,?,?)",
                   "iis", uid, gid, access);
    }
}

static void set_filter_editors(long uid, jnode *gids)
{
    db_run("DELETE FROM filter_editors WHERE user_id=?", "i", uid);
    if (!gids || gids->type != J_ARR) return;
    for (int i = 0; i < gids->n; i++) {
        long gid = jlong(gids->items[i], 0);
        if (gid > 0)
            db_run("INSERT OR IGNORE INTO filter_editors(group_id,user_id) VALUES(?,?)",
                   "ii", gid, uid);
    }
}

void h_user_create(http_req *r, int fd)
{
    jnode *b = jparse(r->body, r->body_len);
    const char *username = jstr(jget(b, "username"), "");
    const char *password = jstr(jget(b, "password"), "");
    if (!username[0] || !password[0]) {
        jfree(b);
        http_err(fd, 400, "username and password are required");
        return;
    }
    if (db_scalar(0, "SELECT COUNT(*) FROM users WHERE username=?", "s", username)) {
        jfree(b);
        http_err(fd, 409, "username already exists");
        return;
    }
    char salt[33], hash[65];
    rand_hex(salt, 16);
    hash_password(salt, password, hash);
    db_run("INSERT INTO users(username,pw_salt,pw_hash,is_admin,is_editor)"
           " VALUES(?,?,?,?,?)", "sssii", username, salt, hash,
           (long)jbool(jget(b, "is_admin"), 0), (long)jbool(jget(b, "is_editor"), 0));
    long uid = (long)sqlite3_last_insert_rowid(DB);
    set_user_groups(uid, jget(b, "group_ids"));
    set_filter_editors(uid, jget(b, "filter_editor_group_ids"));
    jfree(b);
    sbuf out;
    sb_init(&out);
    append_user_json(&out, uid);
    http_send_json(fd, 201, &out);
}

void h_user_update(http_req *r, int fd, long uid, user_t *me)
{
    if (!db_scalar(0, "SELECT COUNT(*) FROM users WHERE id=?", "i", uid)) {
        http_err(fd, 404, "user not found");
        return;
    }
    jnode *b = jparse(r->body, r->body_len);
    int is_admin = jbool(jget(b, "is_admin"), 0);
    int is_editor = jbool(jget(b, "is_editor"), 0);
    if (uid == me->id && !is_admin) {
        jfree(b);
        http_err(fd, 400, "you cannot remove your own administrator role");
        return;
    }
    db_run("UPDATE users SET is_admin=?,is_editor=? WHERE id=?",
           "iii", (long)is_admin, (long)is_editor, uid);
    const char *password = jstr(jget(b, "password"), "");
    if (password[0]) {
        char salt[33], hash[65];
        rand_hex(salt, 16);
        hash_password(salt, password, hash);
        db_run("UPDATE users SET pw_salt=?,pw_hash=? WHERE id=?", "ssi", salt, hash, uid);
        db_run("DELETE FROM sessions WHERE user_id=?", "i", uid);
    }
    if (jget(b, "group_ids")) set_user_groups(uid, jget(b, "group_ids"));
    if (jget(b, "filter_editor_group_ids"))
        set_filter_editors(uid, jget(b, "filter_editor_group_ids"));
    jfree(b);
    sbuf out;
    sb_init(&out);
    append_user_json(&out, uid);
    http_send_json(fd, 200, &out);
}

void h_user_delete(int fd, long uid, user_t *me)
{
    if (uid == me->id) { http_err(fd, 400, "you cannot delete yourself"); return; }
    if (!db_run("DELETE FROM users WHERE id=?", "i", uid)) {
        http_err(fd, 404, "user not found");
        return;
    }
    db_run("DELETE FROM user_groups WHERE user_id=?", "i", uid);
    db_run("DELETE FROM sessions WHERE user_id=?", "i", uid);
    db_run("DELETE FROM subscriptions WHERE user_id=?", "i", uid);
    db_run("DELETE FROM class_perms WHERE user_id=?", "i", uid);
    db_run("DELETE FROM notifications WHERE user_id=?", "i", uid);
    db_run("DELETE FROM filter_editors WHERE user_id=?", "i", uid);
    db_run("DELETE FROM filters WHERE group_id IS NULL AND owner_id=?", "i", uid);
    db_run("DELETE FROM doc_folders WHERE folder_id IN"
           " (SELECT id FROM folders WHERE user_id=?)", "i", uid);
    db_run("DELETE FROM folders WHERE user_id=?", "i", uid);
    db_run("DELETE FROM class_folders WHERE user_id=?", "i", uid);
    db_run("DELETE FROM user_settings WHERE user_id=?", "i", uid);
    http_json(fd, 200, "{\"ok\":true}");
}
