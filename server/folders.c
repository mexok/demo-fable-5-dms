#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- per-group & per-user (private) document folders ---------------- */

folder_owner_t folder_owner(long fid)
{
    folder_owner_t o = { 0, 0 };
    sqlite3_stmt *st = dbq("SELECT IFNULL(group_id,0),IFNULL(user_id,0) FROM folders WHERE id=?",
                          "i", fid);
    if (st && sqlite3_step(st) == SQLITE_ROW) {
        o.group_id = (long)sqlite3_column_int64(st, 0);
        o.user_id = (long)sqlite3_column_int64(st, 1);
    }
    if (st) sqlite3_finalize(st);
    return o;
}

/* may u write to the hierarchy that owns folder fid? (0/1/2 like group_access) */
static int folder_owner_access(user_t *u, folder_owner_t o)
{
    if (o.group_id) return group_access(u, o.group_id);
    if (o.user_id) return (u->is_admin || u->id == o.user_id) ? 2 : 0;
    return 0;
}

static int folder_move_creates_cycle(long fid, long new_parent)
{
    int guard = 0;
    for (long f = new_parent; f > 0 && guard++ < 1000;) {
        if (f == fid) return 1;
        f = db_scalar(0, "SELECT IFNULL(parent_id,0) FROM folders WHERE id=?", "i", f);
    }
    return 0;
}

/* the folder(s) a class pins new documents to, per group and/or per user —
 * own or inherited (the nearest class in the ancestor chain wins per target) */
sqlite3_stmt *effective_class_folders(long cid)
{
    return dbq(
        "WITH RECURSIVE anc(id,depth) AS ("
        "  SELECT ?1,0 UNION"
        "  SELECT c.parent_id,a.depth+1 FROM classes c JOIN anc a ON c.id=a.id"
        "   WHERE c.parent_id IS NOT NULL)"
        " SELECT IFNULL(cf.group_id,0),IFNULL(g.name,''),cf.folder_id,f.name,anc.depth,c2.name,"
        " IFNULL(cf.user_id,0),IFNULL(uu.username,'')"
        " FROM class_folders cf JOIN anc ON cf.class_id=anc.id"
        " LEFT JOIN ugroups g ON g.id=cf.group_id"
        " LEFT JOIN users uu ON uu.id=cf.user_id"
        " JOIN folders f ON f.id=cf.folder_id"
        " JOIN classes c2 ON c2.id=cf.class_id"
        " ORDER BY anc.depth, cf.group_id, cf.user_id", "i", cid);
}

/* on document creation: file it into the class-defined folder of every
 * configured group and user target */
void place_doc_in_class_folders(long doc_id, long cid)
{
    sqlite3_stmt *st = effective_class_folders(cid);
    long done[64]; /* group ids as-is, user ids negated, to share one dedup array */
    int ndone = 0;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        long gid = (long)sqlite3_column_int64(st, 0);
        long fid = (long)sqlite3_column_int64(st, 2);
        long uid = (long)sqlite3_column_int64(st, 6);
        long key = gid ? gid : -uid;
        int seen = 0;
        for (int i = 0; i < ndone && !seen; i++) seen = done[i] == key;
        if (seen) continue; /* a nearer class already mapped this target */
        if (ndone < 64) done[ndone++] = key;
        db_run("INSERT OR IGNORE INTO doc_folders(document_id,folder_id) VALUES(?,?)",
               "ii", doc_id, fid);
    }
    if (st) sqlite3_finalize(st);
}

/* shared by the group- and user-scoped folder-tree endpoints.
 * owner_kind: "group" or "user"; owner_id: the group/user id; access: 0/1/2;
 * private: when true (a user hierarchy viewed by someone other than the
 * owner/admin) the document listing is omitted entirely. */
static void append_folder_tree(sbuf *out, user_t *u, const char *owner_kind, long owner_id,
                               int access, int private_listing)
{
    sb_printf(out, ",\"access\":\"%s\",\"folders\":[", access == 2 ? "write" : "read");
    sqlite3_stmt *st = !strcmp(owner_kind, "group")
        ? dbq("SELECT id,parent_id,name FROM folders WHERE group_id=? ORDER BY name",
              "i", owner_id)
        : dbq("SELECT id,parent_id,name FROM folders WHERE user_id=? ORDER BY name",
              "i", owner_id);
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!first) sb_puts(out, ",");
        first = 0;
        sb_printf(out, "{\"id\":%lld,\"parent_id\":", sqlite3_column_int64(st, 0));
        if (sqlite3_column_type(st, 1) == SQLITE_NULL) sb_puts(out, "null");
        else sb_printf(out, "%lld", sqlite3_column_int64(st, 1));
        sb_puts(out, ",\"name\":");
        sb_jstr(out, ctext(st, 2));
        sb_puts(out, "}");
    }
    if (st) sqlite3_finalize(st);
    sb_puts(out, "],\"documents\":[");
    if (!private_listing) {
        sqlite3_stmt *ds = !strcmp(owner_kind, "group")
            ? dbq("SELECT d.id,d.title,d.class_id,c.name,df.folder_id,IFNULL(u.username,''),"
                  "d.created_at FROM doc_folders df JOIN folders f ON f.id=df.folder_id"
                  " JOIN documents d ON d.id=df.document_id JOIN classes c ON c.id=d.class_id"
                  " LEFT JOIN users u ON u.id=d.created_by"
                  " WHERE f.group_id=? ORDER BY d.title", "i", owner_id)
            : dbq("SELECT d.id,d.title,d.class_id,c.name,df.folder_id,IFNULL(u.username,''),"
                  "d.created_at FROM doc_folders df JOIN folders f ON f.id=df.folder_id"
                  " JOIN documents d ON d.id=df.document_id JOIN classes c ON c.id=d.class_id"
                  " LEFT JOIN users u ON u.id=d.created_by"
                  " WHERE f.user_id=? ORDER BY d.title", "i", owner_id);
        first = 1;
        while (ds && sqlite3_step(ds) == SQLITE_ROW) {
            if (!class_access(u, (long)sqlite3_column_int64(ds, 2))) continue;
            if (!first) sb_puts(out, ",");
            first = 0;
            sb_printf(out, "{\"id\":%lld,\"title\":", sqlite3_column_int64(ds, 0));
            sb_jstr(out, ctext(ds, 1));
            sb_puts(out, ",\"class_name\":");
            sb_jstr(out, ctext(ds, 3));
            sb_printf(out, ",\"folder_id\":%lld,\"created_by\":", sqlite3_column_int64(ds, 4));
            sb_jstr(out, ctext(ds, 5));
            sb_puts(out, ",\"created_at\":");
            sb_jstr(out, ctext(ds, 6));
            sb_puts(out, "}");
        }
        if (ds) sqlite3_finalize(ds);
    }
    sb_puts(out, "]}");
}

void h_group_folders(int fd, user_t *u, long gid)
{
    char *gname = db_scalar_str("SELECT name FROM ugroups WHERE id=?", "i", gid);
    if (!gname) { http_err(fd, 404, "group not found"); return; }
    int access = group_access(u, gid);
    /* editors may browse read-only: they configure class default folders */
    if (!access && u->is_editor) access = 1;
    if (!access) {
        free(gname);
        http_err(fd, 403, "you are not a member of this group");
        return;
    }
    sbuf out;
    sb_init(&out);
    sb_printf(&out, "{\"group_id\":%ld,\"group_name\":", gid);
    sb_jstr(&out, gname);
    free(gname);
    append_folder_tree(&out, u, "group", gid, access, 0);
    http_send_json(fd, 200, &out);
}

/* GET /api/users/:id/folders — a private, per-user folder hierarchy. The
 * owner and administrators get full read/write access; editors get a
 * read-only view of the folder names only (no document listing) so they can
 * pick a target folder when configuring a class's per-user default folder;
 * everyone else is refused, since these hierarchies are otherwise private. */
void h_user_folders(int fd, user_t *u, long target_uid)
{
    char *uname = db_scalar_str("SELECT username FROM users WHERE id=?", "i", target_uid);
    if (!uname) { http_err(fd, 404, "user not found"); return; }
    int is_owner = u->id == target_uid;
    int access = (is_owner || u->is_admin) ? 2 : (u->is_editor ? 1 : 0);
    if (!access) {
        free(uname);
        http_err(fd, 403, "this is a private folder hierarchy");
        return;
    }
    sbuf out;
    sb_init(&out);
    sb_printf(&out, "{\"user_id\":%ld,\"username\":", target_uid);
    sb_jstr(&out, uname);
    free(uname);
    append_folder_tree(&out, u, "user", target_uid, access, !(is_owner || u->is_admin));
    http_send_json(fd, 200, &out);
}

/* create a folder in a group's (write access required) or a user's (owner
 * or admin only) hierarchy */
static void h_folder_create_in(http_req *r, int fd, user_t *u, const char *kind, long owner_id)
{
    int is_group = !strcmp(kind, "group");
    if (is_group) {
        if (!db_scalar(0, "SELECT COUNT(*) FROM ugroups WHERE id=?", "i", owner_id)) {
            http_err(fd, 404, "group not found");
            return;
        }
        if (group_access(u, owner_id) < 2) {
            http_err(fd, 403, "write access to this group is required to modify its folders");
            return;
        }
    } else {
        if (!db_scalar(0, "SELECT COUNT(*) FROM users WHERE id=?", "i", owner_id)) {
            http_err(fd, 404, "user not found");
            return;
        }
        if (u->id != owner_id && !u->is_admin) {
            http_err(fd, 403, "you may only create folders in your own private hierarchy");
            return;
        }
    }
    jnode *b = jparse(r->body, r->body_len);
    const char *name = jstr(jget(b, "name"), "");
    long parent_id = jlong(jget(b, "parent_id"), 0);
    if (!name[0]) { jfree(b); http_err(fd, 400, "folder name is required"); return; }
    if (parent_id > 0) {
        folder_owner_t po = folder_owner(parent_id);
        if (is_group ? po.group_id != owner_id : po.user_id != owner_id) {
            jfree(b);
            http_err(fd, 400, "parent folder does not belong to this hierarchy");
            return;
        }
    }
    long dup = is_group
        ? (parent_id > 0
            ? db_scalar(0, "SELECT COUNT(*) FROM folders WHERE group_id=? AND parent_id=? AND name=?",
                        "iis", owner_id, parent_id, name)
            : db_scalar(0, "SELECT COUNT(*) FROM folders WHERE group_id=? AND parent_id IS NULL"
                           " AND name=?", "is", owner_id, name))
        : (parent_id > 0
            ? db_scalar(0, "SELECT COUNT(*) FROM folders WHERE user_id=? AND parent_id=? AND name=?",
                        "iis", owner_id, parent_id, name)
            : db_scalar(0, "SELECT COUNT(*) FROM folders WHERE user_id=? AND parent_id IS NULL"
                           " AND name=?", "is", owner_id, name));
    if (dup) {
        jfree(b);
        http_err(fd, 409, "a folder with this name already exists here");
        return;
    }
    const char *col = is_group ? "group_id" : "user_id";
    if (parent_id > 0) {
        sbuf sql;
        sb_init(&sql);
        sb_printf(&sql, "INSERT INTO folders(%s,parent_id,name) VALUES(?,?,?)", col);
        db_run(sql.data, "iis", owner_id, parent_id, name);
        sb_free(&sql);
    } else {
        sbuf sql;
        sb_init(&sql);
        sb_printf(&sql, "INSERT INTO folders(%s,parent_id,name) VALUES(?,NULL,?)", col);
        db_run(sql.data, "is", owner_id, name);
        sb_free(&sql);
    }
    jfree(b);
    http_json(fd, 201, "{\"id\":%ld}", (long)sqlite3_last_insert_rowid(DB));
}

void h_folder_create(http_req *r, int fd, user_t *u, long gid)
{
    h_folder_create_in(r, fd, u, "group", gid);
}

void h_user_folder_create(http_req *r, int fd, user_t *u, long target_uid)
{
    h_folder_create_in(r, fd, u, "user", target_uid);
}

void h_folder_update(http_req *r, int fd, user_t *u, long fid)
{
    folder_owner_t o = folder_owner(fid);
    if (!o.group_id && !o.user_id) { http_err(fd, 404, "folder not found"); return; }
    if (folder_owner_access(u, o) < 2) {
        http_err(fd, 403, o.group_id
            ? "write access to this group is required to modify its folders"
            : "you may only modify folders in your own private hierarchy");
        return;
    }
    jnode *b = jparse(r->body, r->body_len);
    const char *name = jstr(jget(b, "name"), "");
    if (name[0]) db_run("UPDATE folders SET name=? WHERE id=?", "si", name, fid);
    jnode *pn = jget(b, "parent_id");
    if (pn) { /* explicit null / 0 moves to the root */
        long parent_id = jlong(pn, 0);
        if (parent_id > 0) {
            folder_owner_t po = folder_owner(parent_id);
            if (po.group_id != o.group_id || po.user_id != o.user_id) {
                jfree(b);
                http_err(fd, 400, "parent folder does not belong to the same hierarchy");
                return;
            }
            if (parent_id == fid || folder_move_creates_cycle(fid, parent_id)) {
                jfree(b);
                http_err(fd, 400, "cannot move a folder into itself");
                return;
            }
            db_run("UPDATE folders SET parent_id=? WHERE id=?", "ii", parent_id, fid);
        } else {
            db_run("UPDATE folders SET parent_id=NULL WHERE id=?", "i", fid);
        }
    }
    jfree(b);
    http_json(fd, 200, "{\"ok\":true}");
}

void h_folder_delete(int fd, user_t *u, long fid)
{
    folder_owner_t o = folder_owner(fid);
    if (!o.group_id && !o.user_id) { http_err(fd, 404, "folder not found"); return; }
    if (folder_owner_access(u, o) < 2) {
        http_err(fd, 403, o.group_id
            ? "write access to this group is required to modify its folders"
            : "you may only modify folders in your own private hierarchy");
        return;
    }
    long parent = db_scalar(0, "SELECT IFNULL(parent_id,0) FROM folders WHERE id=?", "i", fid);
    /* contents move up to the parent folder (or out of the hierarchy at root) */
    if (parent > 0) {
        db_run("UPDATE folders SET parent_id=? WHERE parent_id=?", "ii", parent, fid);
        db_run("UPDATE OR IGNORE doc_folders SET folder_id=? WHERE folder_id=?",
               "ii", parent, fid);
        db_run("DELETE FROM doc_folders WHERE folder_id=?", "i", fid);
    } else {
        db_run("UPDATE folders SET parent_id=NULL WHERE parent_id=?", "i", fid);
        db_run("DELETE FROM doc_folders WHERE folder_id=?", "i", fid);
    }
    db_run("DELETE FROM class_folders WHERE folder_id=?", "i", fid);
    db_run("DELETE FROM folders WHERE id=?", "i", fid);
    http_json(fd, 200, "{\"ok\":true}");
}

/* place/move/remove a document within one group's folder hierarchy, or
 * within the caller's (or, for admins, any user's) private hierarchy */
void h_document_folder(http_req *r, int fd, user_t *u, long doc_id)
{
    long cid = doc_class(doc_id);
    if (!cid) { http_err(fd, 404, "document not found"); return; }
    if (!class_access(u, cid)) { http_err(fd, 403, "no access to this document"); return; }
    jnode *b = jparse(r->body, r->body_len);
    long gid = jlong(jget(b, "group_id"), 0);
    long tuid = jlong(jget(b, "user_id"), 0);
    long fid = jlong(jget(b, "folder_id"), 0);
    jfree(b);
    if (gid > 0 && tuid > 0) {
        http_err(fd, 400, "specify either group_id or user_id, not both");
        return;
    }
    if (gid > 0) {
        if (!db_scalar(0, "SELECT COUNT(*) FROM ugroups WHERE id=?", "i", gid)) {
            http_err(fd, 404, "group not found");
            return;
        }
        if (group_access(u, gid) < 2) {
            http_err(fd, 403, "write access to this group is required to file documents");
            return;
        }
        if (fid > 0 && folder_owner(fid).group_id != gid) {
            http_err(fd, 400, "folder does not belong to this group");
            return;
        }
        /* a document sits in at most one folder per group */
        db_run("DELETE FROM doc_folders WHERE document_id=? AND folder_id IN"
               " (SELECT id FROM folders WHERE group_id=?)", "ii", doc_id, gid);
    } else if (tuid > 0) {
        if (!db_scalar(0, "SELECT COUNT(*) FROM users WHERE id=?", "i", tuid)) {
            http_err(fd, 404, "user not found");
            return;
        }
        if (tuid != u->id && !u->is_admin) {
            http_err(fd, 403, "you may only file documents into your own private hierarchy");
            return;
        }
        if (fid > 0 && folder_owner(fid).user_id != tuid) {
            http_err(fd, 400, "folder does not belong to this hierarchy");
            return;
        }
        /* a document sits in at most one folder per user hierarchy */
        db_run("DELETE FROM doc_folders WHERE document_id=? AND folder_id IN"
               " (SELECT id FROM folders WHERE user_id=?)", "ii", doc_id, tuid);
    } else {
        http_err(fd, 400, "group_id or user_id is required");
        return;
    }
    if (fid > 0)
        db_run("INSERT OR IGNORE INTO doc_folders(document_id,folder_id) VALUES(?,?)",
               "ii", doc_id, fid);
    http_json(fd, 200, "{\"ok\":true}");
}
