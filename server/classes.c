#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- class access & attribute helpers ---------------- */

int class_access(user_t *u, long class_id)
{
    if (u->is_admin) return 1;
    return db_scalar(0,
        "WITH RECURSIVE anc(id) AS ("
        "  SELECT ?1 UNION"
        "  SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
        "   WHERE c.parent_id IS NOT NULL)"
        " SELECT COUNT(*) FROM class_perms p WHERE p.class_id IN (SELECT id FROM anc)"
        " AND (p.user_id=?2 OR p.group_id IN"
        "      (SELECT group_id FROM user_groups WHERE user_id=?2))",
        "ii", class_id, u->id) > 0;
}

int class_exists(long id)
{
    return db_scalar(0, "SELECT COUNT(*) FROM classes WHERE id=?", "i", id) > 0;
}

/* would setting parent_id on class_id create a cycle? */
static int parent_creates_cycle(long class_id, long parent_id)
{
    int guard = 0;
    for (long c = parent_id; c > 0 && guard++ < 1000;) {
        if (c == class_id) return 1;
        c = db_scalar(0, "SELECT IFNULL(parent_id,0) FROM classes WHERE id=?", "i", c);
    }
    return 0;
}

/* ---------------- attribute types & value validation ---------------- */

/* ---------------- attribute types & value validation ---------------- */

static const char *ATTR_TYPES[] = { "text", "date", "int", "uint", "float", "enum", NULL };

static int attr_type_valid(const char *t)
{
    for (int i = 0; ATTR_TYPES[i]; i++) if (!strcmp(t, ATTR_TYPES[i])) return 1;
    return 0;
}

/* validate one attribute value against its class-defined type + constraints.
 * empty values are always accepted here (required-ness is checked separately).
 * returns 1 if ok, 0 with a human-readable message in err otherwise. */
int attr_check_value(const char *type, const char *min_s, const char *max_s,
                            const char *enum_json, const char *value,
                            char *err, size_t errsz)
{
    if (!value || !value[0]) return 1;
    if (!strcmp(type, "date")) {
        int y, mo, d;
        if (strlen(value) != 10 || sscanf(value, "%d-%d-%d", &y, &mo, &d) != 3 ||
            mo < 1 || mo > 12 || d < 1 || d > 31) {
            snprintf(err, errsz, "\"%s\" is not a valid date (expected YYYY-MM-DD)", value);
            return 0;
        }
        return 1;
    }
    if (!strcmp(type, "int") || !strcmp(type, "uint")) {
        char *endp = NULL;
        long v = strtol(value, &endp, 10);
        if (endp == value || *endp) {
            snprintf(err, errsz, "\"%s\" is not a whole number", value);
            return 0;
        }
        if (!strcmp(type, "uint") && v < 0) {
            snprintf(err, errsz, "%ld must not be negative (unsigned integer)", v);
            return 0;
        }
        if (min_s && min_s[0] && v < strtol(min_s, NULL, 10)) {
            snprintf(err, errsz, "%ld is below the minimum of %s", v, min_s);
            return 0;
        }
        if (max_s && max_s[0] && v > strtol(max_s, NULL, 10)) {
            snprintf(err, errsz, "%ld is above the maximum of %s", v, max_s);
            return 0;
        }
        return 1;
    }
    if (!strcmp(type, "float")) {
        char *endp = NULL;
        double v = strtod(value, &endp);
        if (endp == value || *endp) {
            snprintf(err, errsz, "\"%s\" is not a number", value);
            return 0;
        }
        if (min_s && min_s[0] && v < strtod(min_s, NULL)) {
            snprintf(err, errsz, "%g is below the minimum of %s", v, min_s);
            return 0;
        }
        if (max_s && max_s[0] && v > strtod(max_s, NULL)) {
            snprintf(err, errsz, "%g is above the maximum of %s", v, max_s);
            return 0;
        }
        return 1;
    }
    if (!strcmp(type, "enum")) {
        jnode *arr = jparse(enum_json, strlen(enum_json ? enum_json : "[]"));
        int ok = 0;
        if (arr && arr->type == J_ARR)
            for (int i = 0; i < arr->n && !ok; i++)
                if (!strcmp(jstr(arr->items[i], ""), value)) ok = 1;
        if (arr) jfree(arr);
        if (!ok) snprintf(err, errsz, "\"%s\" is not one of the allowed values", value);
        return ok;
    }
    return 1; /* text: anything goes */
}

/* validate the attr_id -> value map of a document create/update payload
 * against the effective (own + inherited) attribute definitions of cid.
 * only attrs that belong to the class hierarchy and carry a non-empty
 * value are checked (unknown ids are silently ignored, same as storage). */
int validate_doc_attrs(jnode *attrs, long cid, char *err, size_t errsz)
{
    if (!attrs || attrs->type != J_OBJ) return 1;
    for (int i = 0; i < attrs->n; i++) {
        long aid = atol(attrs->keys[i]);
        const char *v = jstr(attrs->items[i], "");
        if (aid <= 0 || !v[0]) continue;
        sqlite3_stmt *st = dbq(
            "WITH RECURSIVE anc(id) AS ("
            "  SELECT ?1 UNION SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
            "  WHERE c.parent_id IS NOT NULL)"
            " SELECT name,type,IFNULL(min_val,''),IFNULL(max_val,''),enum_values"
            " FROM class_attrs WHERE id=?2 AND class_id IN (SELECT id FROM anc)",
            "ii", cid, aid);
        if (st && sqlite3_step(st) == SQLITE_ROW) {
            char name[128], type[32], minv[64], maxv[64], enumv[1024], msg[160];
            snprintf(name, sizeof name, "%s", ctext(st, 0));
            snprintf(type, sizeof type, "%s", ctext(st, 1));
            snprintf(minv, sizeof minv, "%s", ctext(st, 2));
            snprintf(maxv, sizeof maxv, "%s", ctext(st, 3));
            snprintf(enumv, sizeof enumv, "%s", ctext(st, 4));
            sqlite3_finalize(st);
            if (!attr_check_value(type, minv, maxv, enumv, v, msg, sizeof msg)) {
                snprintf(err, errsz, "attribute \"%s\": %s", name, msg);
                return 0;
            }
        } else if (st) sqlite3_finalize(st);
    }
    return 1;
}

/* append effective (own + inherited) class attrs as JSON array.
 * Ancestors first so inherited attributes come before own ones. */
static void append_effective_attrs(sbuf *b, long class_id)
{
    sqlite3_stmt *st = dbq(
        "WITH RECURSIVE anc(id,depth) AS ("
        "  SELECT ?1,0 UNION"
        "  SELECT c.parent_id,a.depth+1 FROM classes c JOIN anc a ON c.id=a.id"
        "   WHERE c.parent_id IS NOT NULL)"
        " SELECT ca.id,ca.name,ca.type,ca.required,ca.class_id,c.name,"
        " ca.min_val,ca.max_val,ca.enum_values"
        " FROM class_attrs ca JOIN anc ON ca.class_id=anc.id"
        " JOIN classes c ON c.id=ca.class_id"
        " ORDER BY anc.depth DESC, ca.id", "i", class_id);
    sb_puts(b, "[");
    int first = 1;
    if (st) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (!first) sb_puts(b, ",");
            first = 0;
            long owner = (long)sqlite3_column_int64(st, 4);
            sb_printf(b, "{\"id\":%lld,\"name\":", sqlite3_column_int64(st, 0));
            sb_jstr(b, ctext(st, 1));
            sb_puts(b, ",\"type\":");
            sb_jstr(b, ctext(st, 2));
            sb_printf(b, ",\"required\":%s,\"inherited\":%s,\"from_class\":",
                      sqlite3_column_int(st, 3) ? "true" : "false",
                      owner == class_id ? "false" : "true");
            sb_jstr(b, ctext(st, 5));
            if (sqlite3_column_type(st, 6) == SQLITE_NULL) sb_puts(b, ",\"min\":null");
            else sb_printf(b, ",\"min\":%s", ctext(st, 6));
            if (sqlite3_column_type(st, 7) == SQLITE_NULL) sb_puts(b, ",\"max\":null");
            else sb_printf(b, ",\"max\":%s", ctext(st, 7));
            sb_puts(b, ",\"enum_values\":");
            const char *ev = ctext(st, 8);
            sb_puts(b, ev[0] ? ev : "[]"); /* stored pre-validated JSON array */
            sb_puts(b, "}");
        }
        sqlite3_finalize(st);
    }
    sb_puts(b, "]");
}

/* ---------------- document classes ---------------- */

void h_classes_list(int fd, user_t *u)
{
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "[");
    sqlite3_stmt *st = dbq(
        "SELECT c.id,c.name,c.parent_id,IFNULL(p.name,''),IFNULL(c.description,''),"
        " (SELECT COUNT(*) FROM documents WHERE class_id=c.id),"
        " (SELECT COUNT(*) FROM subscriptions WHERE class_id=c.id AND user_id=?)"
        " FROM classes c LEFT JOIN classes p ON p.id=c.parent_id ORDER BY c.name",
        "i", u->id);
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        long cid = (long)sqlite3_column_int64(st, 0);
        int access = class_access(u, cid);
        /* editors/admins see every class (they manage them);
         * other users only the ones they may use */
        if (!access && !u->is_editor && !u->is_admin) continue;
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"id\":%ld,\"name\":", cid);
        sb_jstr(&out, ctext(st, 1));
        if (sqlite3_column_type(st, 2) == SQLITE_NULL)
            sb_puts(&out, ",\"parent_id\":null");
        else
            sb_printf(&out, ",\"parent_id\":%lld", sqlite3_column_int64(st, 2));
        sb_puts(&out, ",\"parent_name\":");
        sb_jstr(&out, ctext(st, 3));
        sb_puts(&out, ",\"description\":");
        sb_jstr(&out, ctext(st, 4));
        sb_printf(&out, ",\"doc_count\":%lld,\"subscribed\":%s,\"access\":%s}",
                  sqlite3_column_int64(st, 5),
                  sqlite3_column_int64(st, 6) ? "true" : "false",
                  access ? "true" : "false");
    }
    if (st) sqlite3_finalize(st);
    sb_puts(&out, "]");
    http_send_json(fd, 200, &out);
}

void h_class_get(int fd, user_t *u, long cid)
{
    sqlite3_stmt *st = dbq(
        "SELECT c.id,c.name,c.parent_id,IFNULL(p.name,''),IFNULL(c.description,'')"
        " FROM classes c LEFT JOIN classes p ON p.id=c.parent_id WHERE c.id=?",
        "i", cid);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        http_err(fd, 404, "class not found");
        return;
    }
    if (!class_access(u, cid) && !u->is_editor && !u->is_admin) {
        sqlite3_finalize(st);
        http_err(fd, 403, "no access to this document class");
        return;
    }
    sbuf out;
    sb_init(&out);
    sb_printf(&out, "{\"id\":%ld,\"name\":", cid);
    sb_jstr(&out, ctext(st, 1));
    if (sqlite3_column_type(st, 2) == SQLITE_NULL)
        sb_puts(&out, ",\"parent_id\":null");
    else
        sb_printf(&out, ",\"parent_id\":%lld", sqlite3_column_int64(st, 2));
    sb_puts(&out, ",\"parent_name\":");
    sb_jstr(&out, ctext(st, 3));
    sb_puts(&out, ",\"description\":");
    sb_jstr(&out, ctext(st, 4));
    sqlite3_finalize(st);

    sb_puts(&out, ",\"attrs\":");
    append_effective_attrs(&out, cid);
    sb_puts(&out, ",\"workflows\":");
    append_applicable_workflows(&out, cid);

    sb_puts(&out, ",\"perms\":[");
    sqlite3_stmt *ps = dbq(
        "SELECT p.id,p.user_id,u.username,p.group_id,g.name FROM class_perms p"
        " LEFT JOIN users u ON u.id=p.user_id LEFT JOIN ugroups g ON g.id=p.group_id"
        " WHERE p.class_id=?", "i", cid);
    int first = 1;
    while (ps && sqlite3_step(ps) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        if (sqlite3_column_type(ps, 1) != SQLITE_NULL) {
            sb_printf(&out, "{\"user_id\":%lld,\"user_name\":", sqlite3_column_int64(ps, 1));
            sb_jstr(&out, ctext(ps, 2));
        } else {
            sb_printf(&out, "{\"group_id\":%lld,\"group_name\":", sqlite3_column_int64(ps, 3));
            sb_jstr(&out, ctext(ps, 4));
        }
        sb_puts(&out, "}");
    }
    if (ps) sqlite3_finalize(ps);
    sb_puts(&out, "]");

    /* default folder per group and/or user target (own + inherited; the
     * nearest class in the ancestor chain wins per target) */
    sb_puts(&out, ",\"folders\":[");
    sqlite3_stmt *cf = effective_class_folders(cid);
    long fdone[64]; /* group ids as-is, user ids negated, shared dedup key */
    int nfdone = 0;
    first = 1;
    while (cf && sqlite3_step(cf) == SQLITE_ROW) {
        long gid = (long)sqlite3_column_int64(cf, 0);
        long uid = (long)sqlite3_column_int64(cf, 6);
        long key = gid ? gid : -uid;
        int seen = 0;
        for (int i = 0; i < nfdone && !seen; i++) seen = fdone[i] == key;
        if (seen) continue;
        if (nfdone < 64) fdone[nfdone++] = key;
        if (!first) sb_puts(&out, ",");
        first = 0;
        if (gid) {
            sb_printf(&out, "{\"group_id\":%ld,\"group_name\":", gid);
            sb_jstr(&out, ctext(cf, 1));
        } else {
            sb_printf(&out, "{\"user_id\":%ld,\"user_name\":", uid);
            sb_jstr(&out, ctext(cf, 7));
        }
        sb_printf(&out, ",\"folder_id\":%lld,\"folder_name\":", sqlite3_column_int64(cf, 2));
        sb_jstr(&out, ctext(cf, 3));
        sb_printf(&out, ",\"inherited\":%s,\"from_class\":",
                  sqlite3_column_int64(cf, 4) > 0 ? "true" : "false");
        sb_jstr(&out, ctext(cf, 5));
        sb_puts(&out, "}");
    }
    if (cf) sqlite3_finalize(cf);
    sb_puts(&out, "]");

    sb_printf(&out, ",\"doc_count\":%ld,\"subscribed\":%s}",
              db_scalar(0, "SELECT COUNT(*) FROM documents WHERE class_id=?", "i", cid),
              db_scalar(0, "SELECT COUNT(*) FROM subscriptions WHERE class_id=? AND user_id=?",
                        "ii", cid, u->id) ? "true" : "false");
    http_send_json(fd, 200, &out);
}

/* shared by create + update; cid==0 means create. */
void h_class_save(http_req *r, int fd, user_t *u, long cid)
{
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    const char *name = jstr(jget(b, "name"), "");
    if (!name[0]) { jfree(b); http_err(fd, 400, "class name is required"); return; }

    long parent_id = jlong(jget(b, "parent_id"), 0);
    if (parent_id > 0) {
        if (!class_exists(parent_id)) {
            jfree(b);
            http_err(fd, 400, "parent class does not exist");
            return;
        }
        if (cid && (parent_id == cid || parent_creates_cycle(cid, parent_id))) {
            jfree(b);
            http_err(fd, 400, "parent assignment would create an inheritance cycle");
            return;
        }
    }

    long dup = db_scalar(0, "SELECT id FROM classes WHERE name=?", "s", name);
    if (dup && dup != cid) {
        jfree(b);
        http_err(fd, 409, "a class with this name already exists");
        return;
    }

    if (!cid) {
        if (parent_id > 0)
            db_run("INSERT INTO classes(name,parent_id,description,created_by) VALUES(?,?,?,?)",
                   "sisi", name, parent_id, jstr(jget(b, "description"), ""), u->id);
        else
            db_run("INSERT INTO classes(name,parent_id,description,created_by)"
                   " VALUES(?,NULL,?,?)",
                   "ssi", name, jstr(jget(b, "description"), ""), u->id);
        cid = (long)sqlite3_last_insert_rowid(DB);
    } else {
        if (parent_id > 0)
            db_run("UPDATE classes SET name=?,parent_id=?,description=? WHERE id=?",
                   "sisi", name, parent_id, jstr(jget(b, "description"), ""), cid);
        else
            db_run("UPDATE classes SET name=?,parent_id=NULL,description=? WHERE id=?",
                   "ssi", name, jstr(jget(b, "description"), ""), cid);
    }

    /* sync attributes: upsert by name, drop the ones no longer present.
     * supported types: text, date, int, uint, float (all four numeric-ish
     * with optional min/max range) and enum (with a fixed value list). */
    jnode *attrs = jget(b, "attrs");
    sbuf keep;
    sb_init(&keep);
    if (attrs && attrs->type == J_ARR) {
        for (int i = 0; i < attrs->n; i++) {
            jnode *item = attrs->items[i];
            const char *aname = jstr(jget(item, "name"), "");
            const char *atype = jstr(jget(item, "type"), "text");
            long req = jbool(jget(item, "required"), 0);
            if (!aname[0]) continue;
            if (!attr_type_valid(atype)) atype = "text";

            char minbuf[64] = "", maxbuf[64] = "";
            jnode *minn = jget(item, "min"), *maxn = jget(item, "max");
            if (minn && minn->type == J_NUM) snprintf(minbuf, sizeof minbuf, "%g", minn->num);
            if (maxn && maxn->type == J_NUM) snprintf(maxbuf, sizeof maxbuf, "%g", maxn->num);
            if (minbuf[0] && maxbuf[0] && strtod(minbuf, NULL) > strtod(maxbuf, NULL)) {
                sb_free(&keep);
                jfree(b);
                http_err(fd, 400, "attribute minimum must not exceed its maximum");
                return;
            }

            sbuf enumbuf;
            sb_init(&enumbuf);
            sb_puts(&enumbuf, "[");
            jnode *enumarr = jget(item, "enum_values");
            int nenum = 0;
            if (enumarr && enumarr->type == J_ARR) {
                for (int j = 0; j < enumarr->n; j++) {
                    const char *v = jstr(enumarr->items[j], "");
                    if (!v[0]) continue;
                    if (nenum) sb_puts(&enumbuf, ",");
                    sb_jstr(&enumbuf, v);
                    nenum++;
                }
            }
            sb_puts(&enumbuf, "]");
            if (!strcmp(atype, "enum") && !nenum) {
                sb_free(&enumbuf);
                sb_free(&keep);
                jfree(b);
                http_err(fd, 400, "enum attribute requires at least one allowed value");
                return;
            }

            long aid = db_scalar(0,
                "SELECT id FROM class_attrs WHERE class_id=? AND name=?", "is", cid, aname);
            if (aid)
                db_run("UPDATE class_attrs SET type=?,required=?,min_val=?,max_val=?,"
                       "enum_values=? WHERE id=?", "sisssi", atype, req,
                       minbuf[0] ? minbuf : NULL, maxbuf[0] ? maxbuf : NULL, enumbuf.data, aid);
            else {
                db_run("INSERT INTO class_attrs(class_id,name,type,required,min_val,max_val,"
                       "enum_values) VALUES(?,?,?,?,?,?,?)", "ississs", cid, aname, atype,
                       req, minbuf[0] ? minbuf : NULL, maxbuf[0] ? maxbuf : NULL, enumbuf.data);
                aid = (long)sqlite3_last_insert_rowid(DB);
            }
            sb_free(&enumbuf);
            sb_printf(&keep, "%s%ld", keep.len ? "," : "", aid);
        }
    }
    {
        sbuf sql;
        sb_init(&sql);
        sb_printf(&sql, "DELETE FROM class_attrs WHERE class_id=%ld", cid);
        if (keep.len) sb_printf(&sql, " AND id NOT IN (%s)", keep.data);
        db_run(sql.data, NULL);
        sb_free(&sql);
        db_run("DELETE FROM doc_attrs WHERE attr_id NOT IN (SELECT id FROM class_attrs)", NULL);
    }
    sb_free(&keep);

    /* permissions: replace */
    jnode *perms = jget(b, "perms");
    if (perms && perms->type == J_ARR) {
        db_run("DELETE FROM class_perms WHERE class_id=?", "i", cid);
        for (int i = 0; i < perms->n; i++) {
            long puid = jlong(jget(perms->items[i], "user_id"), 0);
            long pgid = jlong(jget(perms->items[i], "group_id"), 0);
            if (puid > 0)
                db_run("INSERT INTO class_perms(class_id,user_id) VALUES(?,?)", "ii", cid, puid);
            else if (pgid > 0)
                db_run("INSERT INTO class_perms(class_id,group_id) VALUES(?,?)", "ii", cid, pgid);
        }
    }

    /* default folders per group and/or per user: replace */
    jnode *cfolders = jget(b, "folders");
    if (cfolders && cfolders->type == J_ARR) {
        db_run("DELETE FROM class_folders WHERE class_id=?", "i", cid);
        for (int i = 0; i < cfolders->n; i++) {
            long fgid = jlong(jget(cfolders->items[i], "group_id"), 0);
            long fuid = jlong(jget(cfolders->items[i], "user_id"), 0);
            long ffid = jlong(jget(cfolders->items[i], "folder_id"), 0);
            if (ffid <= 0) continue;
            folder_owner_t fo = folder_owner(ffid);
            if (fgid > 0 && fo.group_id == fgid)
                db_run("INSERT OR REPLACE INTO class_folders(class_id,group_id,user_id,folder_id)"
                       " VALUES(?,?,NULL,?)", "iii", cid, fgid, ffid);
            else if (fuid > 0 && fo.user_id == fuid)
                db_run("INSERT OR REPLACE INTO class_folders(class_id,group_id,user_id,folder_id)"
                       " VALUES(?,NULL,?,?)", "iii", cid, fuid, ffid);
        }
    }
    jfree(b);
    http_json(fd, 200, "{\"id\":%ld}", cid);
}

void h_class_delete(int fd, long cid)
{
    if (!class_exists(cid)) { http_err(fd, 404, "class not found"); return; }
    if (db_scalar(0, "SELECT COUNT(*) FROM documents WHERE class_id=?", "i", cid)) {
        http_err(fd, 409, "class has documents and cannot be deleted");
        return;
    }
    if (db_scalar(0, "SELECT COUNT(*) FROM classes WHERE parent_id=?", "i", cid)) {
        http_err(fd, 409, "class has child classes and cannot be deleted");
        return;
    }
    db_run("DELETE FROM classes WHERE id=?", "i", cid);
    db_run("DELETE FROM class_attrs WHERE class_id=?", "i", cid);
    db_run("DELETE FROM class_perms WHERE class_id=?", "i", cid);
    db_run("DELETE FROM subscriptions WHERE class_id=?", "i", cid);
    db_run("DELETE FROM class_folders WHERE class_id=?", "i", cid);
    http_json(fd, 200, "{\"ok\":true}");
}

/* GET /api/classes/:id/violations — every document of this exact class whose
 * stored attribute value currently violates the class's attribute type or
 * range/enum constraints (e.g. because the constraint was tightened after
 * the document was created). */
void h_class_violations(int fd, user_t *u, long cid)
{
    if (!class_exists(cid)) { http_err(fd, 404, "class not found"); return; }
    if (!u->is_editor && !u->is_admin) {
        http_err(fd, 403, "editor role required to inspect attribute violations");
        return;
    }
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "[");
    int first = 1;
    sqlite3_stmt *st = dbq(
        "WITH RECURSIVE anc(id) AS ("
        "  SELECT ?1 UNION SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
        "  WHERE c.parent_id IS NOT NULL)"
        " SELECT d.id,d.title,ca.id,ca.name,ca.type,ca.min_val,ca.max_val,ca.enum_values,"
        " IFNULL(da.value,'')"
        " FROM documents d"
        " JOIN class_attrs ca ON ca.class_id IN (SELECT id FROM anc)"
        " LEFT JOIN doc_attrs da ON da.attr_id=ca.id AND da.document_id=d.id"
        " WHERE d.class_id=?1", "i", cid);
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        const char *value = ctext(st, 8);
        char verr[160];
        if (attr_check_value(ctext(st, 4), ctext(st, 5), ctext(st, 6), ctext(st, 7),
                             value, verr, sizeof verr))
            continue;
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"document_id\":%lld,\"document_title\":", sqlite3_column_int64(st, 0));
        sb_jstr(&out, ctext(st, 1));
        sb_printf(&out, ",\"attr_id\":%lld,\"attr_name\":", sqlite3_column_int64(st, 2));
        sb_jstr(&out, ctext(st, 3));
        sb_puts(&out, ",\"value\":");
        sb_jstr(&out, value);
        sb_puts(&out, ",\"reason\":");
        sb_jstr(&out, verr);
        sb_puts(&out, "}");
    }
    if (st) sqlite3_finalize(st);
    sb_puts(&out, "]");
    http_send_json(fd, 200, &out);
}
