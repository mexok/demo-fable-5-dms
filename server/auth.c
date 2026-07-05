#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- auth helpers ---------------- */

int auth_user(http_req *r, user_t *u)
{
    if (!r->token[0]) return -1;
    sqlite3_stmt *st = dbq(
        "SELECT u.id,u.username,u.is_admin,u.is_editor FROM sessions s"
        " JOIN users u ON u.id=s.user_id WHERE s.token=?", "s", r->token);
    if (!st) return -1;
    int ok = -1;
    if (sqlite3_step(st) == SQLITE_ROW) {
        u->id = (long)sqlite3_column_int64(st, 0);
        snprintf(u->username, sizeof u->username, "%s", sqlite3_column_text(st, 1));
        u->is_admin = sqlite3_column_int(st, 2);
        u->is_editor = sqlite3_column_int(st, 3);
        ok = 0;
    }
    sqlite3_finalize(st);
    return ok;
}

void hash_password(const char *salt, const char *password, char out[65])
{
    char buf[512];
    snprintf(buf, sizeof buf, "%s%s", salt, password);
    sha256_hex(buf, strlen(buf), out);
}

/* ---------------- auth endpoints ---------------- */

void h_login(http_req *r, int fd)
{
    jnode *b = jparse(r->body, r->body_len);
    const char *username = jstr(jget(b, "username"), "");
    const char *password = jstr(jget(b, "password"), "");
    sqlite3_stmt *st = dbq(
        "SELECT id,pw_salt,pw_hash FROM users WHERE username=?", "s", username);
    long uid = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW) {
        char hash[65];
        hash_password(ctext(st, 1), password, hash);
        if (!strcmp(hash, ctext(st, 2)))
            uid = (long)sqlite3_column_int64(st, 0);
    }
    if (st) sqlite3_finalize(st);
    jfree(b);
    if (!uid) { http_err(fd, 401, "invalid username or password"); return; }
    char token[65];
    rand_hex(token, 32);
    db_run("INSERT INTO sessions(token,user_id) VALUES(?,?)", "si", token, uid);
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "{\"token\":");
    sb_jstr(&out, token);
    sb_puts(&out, ",\"user\":");
    append_user_json(&out, uid);
    sb_puts(&out, "}");
    http_send_json(fd, 200, &out);
}

void h_logout(http_req *r, int fd)
{
    db_run("DELETE FROM sessions WHERE token=?", "s", r->token);
    http_json(fd, 200, "{\"ok\":true}");
}
