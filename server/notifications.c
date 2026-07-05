#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- notification helpers ---------------- */

void notify_subscribers(long class_id, long actor, long doc_id, const char *msg)
{
    sqlite3_stmt *st = dbq(
        "SELECT user_id FROM subscriptions WHERE class_id=? AND user_id<>?",
        "ii", class_id, actor);
    if (!st) return;
    while (sqlite3_step(st) == SQLITE_ROW) {
        long uid = (long)sqlite3_column_int64(st, 0);
        db_run("INSERT INTO notifications(user_id,message,document_id) VALUES(?,?,?)",
               "isi", uid, msg, doc_id);
    }
    sqlite3_finalize(st);
}

/* ---------------- notifications & subscriptions ---------------- */

void h_notifications(int fd, user_t *u)
{
    sbuf out;
    sb_init(&out);
    sb_printf(&out, "{\"unread\":%ld,\"items\":[",
              db_scalar(0, "SELECT COUNT(*) FROM notifications WHERE user_id=? AND read=0",
                        "i", u->id));
    sqlite3_stmt *st = dbq(
        "SELECT id,message,document_id,created_at,read FROM notifications"
        " WHERE user_id=? ORDER BY id DESC LIMIT 200", "i", u->id);
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"id\":%lld,\"message\":", sqlite3_column_int64(st, 0));
        sb_jstr(&out, ctext(st, 1));
        if (sqlite3_column_type(st, 2) == SQLITE_NULL)
            sb_puts(&out, ",\"document_id\":null");
        else
            sb_printf(&out, ",\"document_id\":%lld", sqlite3_column_int64(st, 2));
        sb_puts(&out, ",\"created_at\":");
        sb_jstr(&out, ctext(st, 3));
        sb_printf(&out, ",\"read\":%s}", sqlite3_column_int(st, 4) ? "true" : "false");
    }
    if (st) sqlite3_finalize(st);
    sb_puts(&out, "]}");
    http_send_json(fd, 200, &out);
}

void h_notifications_read(int fd, user_t *u)
{
    db_run("UPDATE notifications SET read=1 WHERE user_id=?", "i", u->id);
    http_json(fd, 200, "{\"ok\":true}");
}

void h_subscribe(http_req *r, int fd, user_t *u)
{
    jnode *b = jparse(r->body, r->body_len);
    long cid = jlong(jget(b, "class_id"), 0);
    int on = jbool(jget(b, "on"), 1);
    jfree(b);
    if (!class_exists(cid)) { http_err(fd, 404, "class not found"); return; }
    if (!class_access(u, cid) && !u->is_editor && !u->is_admin) {
        http_err(fd, 403, "no access to this document class");
        return;
    }
    if (on)
        db_run("INSERT OR IGNORE INTO subscriptions(user_id,class_id) VALUES(?,?)",
               "ii", u->id, cid);
    else
        db_run("DELETE FROM subscriptions WHERE user_id=? AND class_id=?", "ii", u->id, cid);
    http_json(fd, 200, "{\"ok\":true,\"subscribed\":%s}", on ? "true" : "false");
}
