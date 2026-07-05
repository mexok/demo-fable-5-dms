#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- saved filters ---------------- */

/* may the user modify a filter in this scope? */
static int filter_scope_editable(user_t *u, long group_id, long owner_id)
{
    if (group_id > 0) return can_edit_group_filters(u, group_id);
    return u->is_admin || owner_id == u->id;
}

static void append_filter_rows(sbuf *out, sqlite3_stmt *st)
{
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!first) sb_puts(out, ",");
        first = 0;
        sb_printf(out, "{\"id\":%lld,\"name\":", sqlite3_column_int64(st, 0));
        sb_jstr(out, ctext(st, 1));
        if (sqlite3_column_type(st, 2) == SQLITE_NULL) sb_puts(out, ",\"parent_id\":null");
        else sb_printf(out, ",\"parent_id\":%lld", sqlite3_column_int64(st, 2));
        sb_printf(out, ",\"is_folder\":%s,\"position\":%lld,\"definition\":",
                  sqlite3_column_int(st, 3) ? "true" : "false", sqlite3_column_int64(st, 4));
        const char *def = ctext(st, 5);
        sb_puts(out, def[0] ? def : "{}"); /* stored pre-validated JSON */
        sb_puts(out, "}");
    }
    if (st) sqlite3_finalize(st);
}

void h_filters_list(int fd, user_t *u)
{
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "{\"personal\":[");
    append_filter_rows(&out, dbq(
        "SELECT id,name,parent_id,is_folder,position,definition FROM filters"
        " WHERE group_id IS NULL AND owner_id=? ORDER BY position,id", "i", u->id));
    sb_puts(&out, "],\"groups\":[");
    /* group filters are visible to members, the group's filter editors and admins */
    sqlite3_stmt *gs = dbq(
        "SELECT g.id,g.name FROM ugroups g WHERE ?1"
        " OR EXISTS(SELECT 1 FROM user_groups WHERE group_id=g.id AND user_id=?2)"
        " OR EXISTS(SELECT 1 FROM filter_editors WHERE group_id=g.id AND user_id=?2)"
        " ORDER BY g.name", "ii", (long)u->is_admin, u->id);
    int first = 1;
    while (gs && sqlite3_step(gs) == SQLITE_ROW) {
        long gid = (long)sqlite3_column_int64(gs, 0);
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"group_id\":%ld,\"group_name\":", gid);
        sb_jstr(&out, ctext(gs, 1));
        sb_printf(&out, ",\"can_edit\":%s,\"filters\":[",
                  can_edit_group_filters(u, gid) ? "true" : "false");
        append_filter_rows(&out, dbq(
            "SELECT id,name,parent_id,is_folder,position,definition FROM filters"
            " WHERE group_id=? ORDER BY position,id", "i", gid));
        sb_puts(&out, "]}");
    }
    if (gs) sqlite3_finalize(gs);
    sb_puts(&out, "]}");
    http_send_json(fd, 200, &out);
}

/* does parent_id denote a folder in the same scope? */
static int filter_parent_ok(long parent_id, long group_id, long owner_id)
{
    if (parent_id <= 0) return 1;
    if (group_id > 0)
        return db_scalar(0, "SELECT COUNT(*) FROM filters WHERE id=? AND group_id=?"
                            " AND is_folder=1", "ii", parent_id, group_id) > 0;
    return db_scalar(0, "SELECT COUNT(*) FROM filters WHERE id=? AND group_id IS NULL"
                        " AND owner_id=? AND is_folder=1", "ii", parent_id, owner_id) > 0;
}

void h_filter_create(http_req *r, int fd, user_t *u)
{
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    const char *name = jstr(jget(b, "name"), "");
    long group_id = jlong(jget(b, "group_id"), 0);
    long parent_id = jlong(jget(b, "parent_id"), 0);
    int is_folder = jbool(jget(b, "is_folder"), 0);
    const char *def = jstr(jget(b, "definition"), "{}");
    if (!name[0]) { jfree(b); http_err(fd, 400, "filter name is required"); return; }
    if (group_id > 0) {
        if (!db_scalar(0, "SELECT COUNT(*) FROM ugroups WHERE id=?", "i", group_id)) {
            jfree(b);
            http_err(fd, 404, "group not found");
            return;
        }
        if (!can_edit_group_filters(u, group_id)) {
            jfree(b);
            http_err(fd, 403, "you may not edit this group's filters");
            return;
        }
    }
    jnode *check = jparse(def, strlen(def));
    if (!check) { jfree(b); http_err(fd, 400, "definition must be valid JSON"); return; }
    jfree(check);
    if (!filter_parent_ok(parent_id, group_id, u->id)) {
        jfree(b);
        http_err(fd, 400, "parent must be a filter folder in the same scope");
        return;
    }
    long pos;
    if (group_id > 0)
        pos = db_scalar(-1, "SELECT IFNULL(MAX(position),-1) FROM filters WHERE group_id=?"
                            " AND IFNULL(parent_id,0)=?", "ii", group_id, parent_id) + 1;
    else
        pos = db_scalar(-1, "SELECT IFNULL(MAX(position),-1) FROM filters WHERE group_id IS NULL"
                            " AND owner_id=? AND IFNULL(parent_id,0)=?", "ii", u->id, parent_id) + 1;
    if (group_id > 0) {
        if (parent_id > 0)
            db_run("INSERT INTO filters(name,group_id,owner_id,parent_id,is_folder,position,"
                   "definition,created_by) VALUES(?,?,NULL,?,?,?,?,?)", "siiiisi",
                   name, group_id, parent_id, (long)is_folder, pos, def, u->id);
        else
            db_run("INSERT INTO filters(name,group_id,owner_id,parent_id,is_folder,position,"
                   "definition,created_by) VALUES(?,?,NULL,NULL,?,?,?,?)", "siiisi",
                   name, group_id, (long)is_folder, pos, def, u->id);
    } else {
        if (parent_id > 0)
            db_run("INSERT INTO filters(name,group_id,owner_id,parent_id,is_folder,position,"
                   "definition,created_by) VALUES(?,NULL,?,?,?,?,?,?)", "siiiisi",
                   name, u->id, parent_id, (long)is_folder, pos, def, u->id);
        else
            db_run("INSERT INTO filters(name,group_id,owner_id,parent_id,is_folder,position,"
                   "definition,created_by) VALUES(?,NULL,?,NULL,?,?,?,?)", "siiisi",
                   name, u->id, (long)is_folder, pos, def, u->id);
    }
    jfree(b);
    http_json(fd, 201, "{\"id\":%ld}", (long)sqlite3_last_insert_rowid(DB));
}

void h_filter_update(http_req *r, int fd, user_t *u, long fid)
{
    sqlite3_stmt *st = dbq("SELECT IFNULL(group_id,0),IFNULL(owner_id,0),is_folder"
                           " FROM filters WHERE id=?", "i", fid);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        http_err(fd, 404, "filter not found");
        return;
    }
    long group_id = (long)sqlite3_column_int64(st, 0);
    long owner_id = (long)sqlite3_column_int64(st, 1);
    int is_folder = sqlite3_column_int(st, 2);
    sqlite3_finalize(st);
    if (!filter_scope_editable(u, group_id, owner_id)) {
        http_err(fd, 403, "you may not edit this filter");
        return;
    }
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    const char *name = jstr(jget(b, "name"), "");
    if (name[0]) db_run("UPDATE filters SET name=? WHERE id=?", "si", name, fid);
    const char *def = jstr(jget(b, "definition"), NULL);
    if (def) {
        jnode *check = jparse(def, strlen(def));
        if (!check) { jfree(b); http_err(fd, 400, "definition must be valid JSON"); return; }
        jfree(check);
        db_run("UPDATE filters SET definition=? WHERE id=?", "si", def, fid);
    }
    jnode *pn = jget(b, "parent_id");
    long parent_id = pn ? jlong(pn, 0) : -1;
    if (pn) {
        if (!filter_parent_ok(parent_id, group_id, owner_id)) {
            jfree(b);
            http_err(fd, 400, "parent must be a filter folder in the same scope");
            return;
        }
        /* folders must not be moved into their own subtree */
        if (is_folder) {
            int guard = 0;
            for (long p = parent_id; p > 0 && guard++ < 1000;) {
                if (p == fid) {
                    jfree(b);
                    http_err(fd, 400, "cannot move a folder into itself");
                    return;
                }
                p = db_scalar(0, "SELECT IFNULL(parent_id,0) FROM filters WHERE id=?", "i", p);
            }
        }
        if (parent_id > 0)
            db_run("UPDATE filters SET parent_id=? WHERE id=?", "ii", parent_id, fid);
        else
            db_run("UPDATE filters SET parent_id=NULL WHERE id=?", "i", fid);
    }
    jnode *posn = jget(b, "position");
    if (posn) {
        long pos = jlong(posn, 0);
        if (pos < 0) pos = 0;
        long eff_parent = parent_id >= 0 ? parent_id
            : db_scalar(0, "SELECT IFNULL(parent_id,0) FROM filters WHERE id=?", "i", fid);
        /* make room among the siblings, then drop the filter in */
        if (group_id > 0)
            db_run("UPDATE filters SET position=position+1 WHERE group_id=?"
                   " AND IFNULL(parent_id,0)=? AND position>=? AND id<>?",
                   "iiii", group_id, eff_parent, pos, fid);
        else
            db_run("UPDATE filters SET position=position+1 WHERE group_id IS NULL"
                   " AND owner_id=? AND IFNULL(parent_id,0)=? AND position>=? AND id<>?",
                   "iiii", owner_id, eff_parent, pos, fid);
        db_run("UPDATE filters SET position=? WHERE id=?", "ii", pos, fid);
    }
    jfree(b);
    http_json(fd, 200, "{\"ok\":true}");
}

void h_filter_delete(int fd, user_t *u, long fid)
{
    sqlite3_stmt *st = dbq("SELECT IFNULL(group_id,0),IFNULL(owner_id,0) FROM filters"
                           " WHERE id=?", "i", fid);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        http_err(fd, 404, "filter not found");
        return;
    }
    long group_id = (long)sqlite3_column_int64(st, 0);
    long owner_id = (long)sqlite3_column_int64(st, 1);
    sqlite3_finalize(st);
    if (!filter_scope_editable(u, group_id, owner_id)) {
        http_err(fd, 403, "you may not edit this filter");
        return;
    }
    /* folders are deleted together with everything inside them */
    db_run("WITH RECURSIVE sub(id) AS ("
           "  SELECT ?1 UNION SELECT f.id FROM filters f JOIN sub s ON f.parent_id=s.id)"
           " DELETE FROM filters WHERE id IN (SELECT id FROM sub)", "i", fid);
    http_json(fd, 200, "{\"ok\":true}");
}
