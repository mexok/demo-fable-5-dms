#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- group helpers ---------------- */

int user_in_group_name(long uid, const char *gname)
{
    return db_scalar(0,
        "SELECT COUNT(*) FROM user_groups ug JOIN ugroups g ON g.id=ug.group_id"
        " WHERE ug.user_id=? AND g.name=?", "is", uid, gname) > 0;
}

/* access to a group's folder hierarchy: 0 = none, 1 = read, 2 = write */
int group_access(user_t *u, long gid)
{
    if (u->is_admin) return 2;
    char *a = db_scalar_str("SELECT access FROM user_groups WHERE user_id=? AND group_id=?",
                            "ii", u->id, gid);
    if (!a) return 0;
    int r = strcmp(a, "read") ? 2 : 1;
    free(a);
    return r;
}

/* may the user edit the filters assigned to a group? (separate from membership) */
int can_edit_group_filters(user_t *u, long gid)
{
    if (u->is_admin) return 1;
    return db_scalar(0, "SELECT COUNT(*) FROM filter_editors WHERE group_id=? AND user_id=?",
                     "ii", gid, u->id) > 0;
}

/* ---------------- groups endpoints ---------------- */

void h_groups_list(int fd)
{
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "[");
    sqlite3_stmt *st = dbq(
        "SELECT g.id,g.name,(SELECT COUNT(*) FROM user_groups WHERE group_id=g.id)"
        " FROM ugroups g ORDER BY g.name", NULL);
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"id\":%lld,\"name\":", sqlite3_column_int64(st, 0));
        sb_jstr(&out, ctext(st, 1));
        sb_printf(&out, ",\"member_count\":%lld}", sqlite3_column_int64(st, 2));
    }
    if (st) sqlite3_finalize(st);
    sb_puts(&out, "]");
    http_send_json(fd, 200, &out);
}

void h_group_create(http_req *r, int fd)
{
    jnode *b = jparse(r->body, r->body_len);
    const char *name = jstr(jget(b, "name"), "");
    if (!name[0]) { jfree(b); http_err(fd, 400, "group name is required"); return; }
    if (db_scalar(0, "SELECT COUNT(*) FROM ugroups WHERE name=?", "s", name)) {
        jfree(b);
        http_err(fd, 409, "group already exists");
        return;
    }
    db_run("INSERT INTO ugroups(name) VALUES(?)", "s", name);
    long gid = (long)sqlite3_last_insert_rowid(DB);
    jfree(b);
    http_json(fd, 201, "{\"id\":%ld}", gid);
}

void h_group_delete(int fd, long gid)
{
    if (!db_run("DELETE FROM ugroups WHERE id=?", "i", gid)) {
        http_err(fd, 404, "group not found");
        return;
    }
    db_run("DELETE FROM user_groups WHERE group_id=?", "i", gid);
    db_run("DELETE FROM class_perms WHERE group_id=?", "i", gid);
    db_run("DELETE FROM doc_folders WHERE folder_id IN (SELECT id FROM folders WHERE group_id=?)",
           "i", gid);
    db_run("DELETE FROM folders WHERE group_id=?", "i", gid);
    db_run("DELETE FROM class_folders WHERE group_id=?", "i", gid);
    db_run("DELETE FROM filters WHERE group_id=?", "i", gid);
    db_run("DELETE FROM filter_editors WHERE group_id=?", "i", gid);
    http_json(fd, 200, "{\"ok\":true}");
}
