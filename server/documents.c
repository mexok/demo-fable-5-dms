#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* ---------------- filename sanitization ---------------- */

static void sanitize_filename(const char *in, char *out, size_t outsz)
{
    const char *base = strrchr(in, '/');
    base = base ? base + 1 : in;
    size_t o = 0;
    for (const char *p = base; *p && o < outsz - 1; p++) {
        char c = *p;
        if (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_' || c == ' ')
            out[o++] = c;
        else
            out[o++] = '_';
    }
    out[o] = 0;
    if (!out[0]) snprintf(out, outsz, "file");
}

/* ---------------- documents ---------------- */

static int store_version(long doc_id, jnode *file, long uploader, char *errmsg, size_t errsz)
{
    const char *fname = jstr(jget(file, "filename"), "");
    const char *data = jstr(jget(file, "data"), NULL);
    if (!fname[0] || !data) {
        snprintf(errmsg, errsz, "file requires 'filename' and base64 'data'");
        return -1;
    }
    size_t rawlen = 0;
    unsigned char *raw = b64_decode(data, &rawlen);
    if (!raw) { snprintf(errmsg, errsz, "invalid base64 file data"); return -1; }
    long version = db_scalar(0,
        "SELECT IFNULL(MAX(version),0) FROM doc_versions WHERE document_id=?", "i", doc_id) + 1;
    char safe[256], path[1024];
    sanitize_filename(fname, safe, sizeof safe);
    snprintf(path, sizeof path, "%s/doc%ld_v%ld_%s", FILES_DIR, doc_id, version, safe);
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(raw);
        snprintf(errmsg, errsz, "cannot store file on server");
        return -1;
    }
    fwrite(raw, 1, rawlen, f);
    fclose(f);
    free(raw);
    db_run("INSERT INTO doc_versions(document_id,version,filename,path,size,uploaded_by)"
           " VALUES(?,?,?,?,?,?)", "iissii", doc_id, version, safe, path, (long)rawlen, uploader);
    search_index_version((long)sqlite3_last_insert_rowid(DB), doc_id, path);
    return (int)version;
}

void h_documents_list(http_req *r, int fd, user_t *u)
{
    char cidbuf[32];
    long filter_cid = qparam(r, "class_id", cidbuf, sizeof cidbuf) ? atol(cidbuf) : 0;
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "[");
    sqlite3_stmt *st = dbq(
        "SELECT d.id,d.title,d.class_id,c.name,d.created_at,IFNULL(u.username,''),"
        " (SELECT COUNT(*) FROM doc_versions WHERE document_id=d.id)"
        " FROM documents d JOIN classes c ON c.id=d.class_id"
        " LEFT JOIN users u ON u.id=d.created_by"
        " WHERE (?1=0 OR d.class_id=?1) ORDER BY d.id DESC", "i", filter_cid);
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        long cid = (long)sqlite3_column_int64(st, 2);
        if (!class_access(u, cid)) continue;
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"id\":%lld,\"title\":", sqlite3_column_int64(st, 0));
        sb_jstr(&out, ctext(st, 1));
        sb_printf(&out, ",\"class_id\":%ld,\"class_name\":", cid);
        sb_jstr(&out, ctext(st, 3));
        sb_puts(&out, ",\"created_at\":");
        sb_jstr(&out, ctext(st, 4));
        sb_puts(&out, ",\"created_by\":");
        sb_jstr(&out, ctext(st, 5));
        sb_printf(&out, ",\"version_count\":%lld}", sqlite3_column_int64(st, 6));
    }
    if (st) sqlite3_finalize(st);
    sb_puts(&out, "]");
    http_send_json(fd, 200, &out);
}

void h_document_create(http_req *r, int fd, user_t *u)
{
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    long cid = jlong(jget(b, "class_id"), 0);
    const char *title = jstr(jget(b, "title"), "");
    if (!cid || !title[0]) {
        jfree(b);
        http_err(fd, 400, "class_id and title are required");
        return;
    }
    if (!class_exists(cid)) { jfree(b); http_err(fd, 404, "class not found"); return; }
    if (!class_access(u, cid)) {
        jfree(b);
        http_err(fd, 403, "no access to this document class");
        return;
    }

    /* required attributes must be provided (effective set incl. inherited) */
    jnode *attrs = jget(b, "attrs"); /* object: attr_id -> value */
    sqlite3_stmt *st = dbq(
        "WITH RECURSIVE anc(id) AS ("
        "  SELECT ?1 UNION SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
        "  WHERE c.parent_id IS NOT NULL)"
        " SELECT id,name,required FROM class_attrs WHERE class_id IN (SELECT id FROM anc)",
        "i", cid);
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!sqlite3_column_int(st, 2)) continue;
        char key[32];
        snprintf(key, sizeof key, "%lld", sqlite3_column_int64(st, 0));
        const char *v = jstr(jget(attrs, key), "");
        if (!v[0]) {
            sbuf e;
            sb_init(&e);
            sb_printf(&e, "required attribute \"%s\" is missing", ctext(st, 1));
            http_err(fd, 400, e.data);
            sb_free(&e);
            sqlite3_finalize(st);
            jfree(b);
            return;
        }
    }
    if (st) sqlite3_finalize(st);

    char attr_err[256];
    if (!validate_doc_attrs(attrs, cid, attr_err, sizeof attr_err)) {
        jfree(b);
        http_err(fd, 400, attr_err);
        return;
    }

    db_run("INSERT INTO documents(class_id,title,created_by) VALUES(?,?,?)",
           "isi", cid, title, u->id);
    long doc_id = (long)sqlite3_last_insert_rowid(DB);

    if (attrs && attrs->type == J_OBJ) {
        for (int i = 0; i < attrs->n; i++) {
            long aid = atol(attrs->keys[i]);
            const char *v = jstr(attrs->items[i], "");
            /* only accept attrs that belong to the class hierarchy */
            if (aid > 0 && db_scalar(0,
                "WITH RECURSIVE anc(id) AS ("
                "  SELECT ?1 UNION SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
                "  WHERE c.parent_id IS NOT NULL)"
                " SELECT COUNT(*) FROM class_attrs WHERE id=?2"
                " AND class_id IN (SELECT id FROM anc)", "ii", cid, aid))
                db_run("INSERT INTO doc_attrs(document_id,attr_id,value) VALUES(?,?,?)",
                       "iis", doc_id, aid, v);
        }
    }

    place_doc_in_class_folders(doc_id, cid);

    jnode *file = jget(b, "file");
    int file_error = 0;
    if (file && file->type == J_OBJ) {
        char err[256];
        if (store_version(doc_id, file, u->id, err, sizeof err) < 0)
            file_error = 1; /* document is created; report file problem */
    }

    sbuf msg;
    sb_init(&msg);
    sb_printf(&msg, "New document \"%s\" created by %s", title, u->username);
    notify_subscribers(cid, u->id, doc_id, msg.data);
    sb_free(&msg);
    jfree(b);

    auto_start_workflows(doc_id, cid, u, WF_EVENT_UPLOAD);
    auto_start_workflows(doc_id, cid, u, WF_EVENT_ATTRS);

    if (file_error) http_json(fd, 201, "{\"id\":%ld,\"file_error\":true}", doc_id);
    else http_json(fd, 201, "{\"id\":%ld}", doc_id);
}

long doc_class(long doc_id)
{
    return db_scalar(0, "SELECT class_id FROM documents WHERE id=?", "i", doc_id);
}

void h_document_get(int fd, user_t *u, long doc_id)
{
    sqlite3_stmt *st = dbq(
        "SELECT d.id,d.title,d.class_id,c.name,d.created_at,IFNULL(u.username,'')"
        " FROM documents d JOIN classes c ON c.id=d.class_id"
        " LEFT JOIN users u ON u.id=d.created_by WHERE d.id=?", "i", doc_id);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        http_err(fd, 404, "document not found");
        return;
    }
    long cid = (long)sqlite3_column_int64(st, 2);
    if (!class_access(u, cid)) {
        sqlite3_finalize(st);
        http_err(fd, 403, "no access to this document");
        return;
    }
    sbuf out;
    sb_init(&out);
    sb_printf(&out, "{\"id\":%ld,\"title\":", doc_id);
    sb_jstr(&out, ctext(st, 1));
    sb_printf(&out, ",\"class_id\":%ld,\"class_name\":", cid);
    sb_jstr(&out, ctext(st, 3));
    sb_puts(&out, ",\"created_at\":");
    sb_jstr(&out, ctext(st, 4));
    sb_puts(&out, ",\"created_by\":");
    sb_jstr(&out, ctext(st, 5));
    sqlite3_finalize(st);

    /* attributes: effective defs + stored values */
    sb_puts(&out, ",\"attrs\":[");
    sqlite3_stmt *as = dbq(
        "WITH RECURSIVE anc(id,depth) AS ("
        "  SELECT ?1,0 UNION SELECT c.parent_id,a.depth+1 FROM classes c"
        "  JOIN anc a ON c.id=a.id WHERE c.parent_id IS NOT NULL)"
        " SELECT ca.id,ca.name,ca.type,ca.required,IFNULL(da.value,''),"
        " ca.min_val,ca.max_val,ca.enum_values"
        " FROM class_attrs ca JOIN anc ON ca.class_id=anc.id"
        " LEFT JOIN doc_attrs da ON da.attr_id=ca.id AND da.document_id=?2"
        " ORDER BY anc.depth DESC, ca.id", "ii", cid, doc_id);
    int first = 1;
    while (as && sqlite3_step(as) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        const char *type = ctext(as, 2), *value = ctext(as, 4);
        char verr[160] = "";
        int violates = !attr_check_value(type, ctext(as, 5), ctext(as, 6), ctext(as, 7),
                                         value, verr, sizeof verr);
        sb_printf(&out, "{\"id\":%lld,\"name\":", sqlite3_column_int64(as, 0));
        sb_jstr(&out, ctext(as, 1));
        sb_puts(&out, ",\"type\":");
        sb_jstr(&out, type);
        sb_printf(&out, ",\"required\":%s,\"value\":", sqlite3_column_int(as, 3) ? "true" : "false");
        sb_jstr(&out, value);
        if (sqlite3_column_type(as, 5) == SQLITE_NULL) sb_puts(&out, ",\"min\":null");
        else sb_printf(&out, ",\"min\":%s", ctext(as, 5));
        if (sqlite3_column_type(as, 6) == SQLITE_NULL) sb_puts(&out, ",\"max\":null");
        else sb_printf(&out, ",\"max\":%s", ctext(as, 6));
        sb_puts(&out, ",\"enum_values\":");
        const char *ev = ctext(as, 7);
        sb_puts(&out, ev[0] ? ev : "[]");
        sb_printf(&out, ",\"violates\":%s,\"violation_reason\":", violates ? "true" : "false");
        sb_jstr(&out, verr);
        sb_puts(&out, "}");
    }
    if (as) sqlite3_finalize(as);
    sb_puts(&out, "]");

    /* versions */
    sb_puts(&out, ",\"versions\":[");
    sqlite3_stmt *vs = dbq(
        "SELECT v.version,v.filename,v.size,v.uploaded_at,IFNULL(u.username,'')"
        " FROM doc_versions v LEFT JOIN users u ON u.id=v.uploaded_by"
        " WHERE v.document_id=? ORDER BY v.version DESC", "i", doc_id);
    first = 1;
    while (vs && sqlite3_step(vs) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"version\":%lld,\"filename\":", sqlite3_column_int64(vs, 0));
        sb_jstr(&out, ctext(vs, 1));
        sb_printf(&out, ",\"size\":%lld,\"uploaded_at\":", sqlite3_column_int64(vs, 2));
        sb_jstr(&out, ctext(vs, 3));
        sb_puts(&out, ",\"uploaded_by\":");
        sb_jstr(&out, ctext(vs, 4));
        sb_puts(&out, "}");
    }
    if (vs) sqlite3_finalize(vs);
    sb_puts(&out, "]");

    /* linked documents (both directions) */
    sb_puts(&out, ",\"links\":[");
    sqlite3_stmt *ls = dbq(
        "SELECT d.id,d.title,c.name,'out' FROM doc_links l"
        " JOIN documents d ON d.id=l.linked_document_id"
        " JOIN classes c ON c.id=d.class_id WHERE l.document_id=?1"
        " UNION ALL"
        " SELECT d.id,d.title,c.name,'in' FROM doc_links l"
        " JOIN documents d ON d.id=l.document_id"
        " JOIN classes c ON c.id=d.class_id WHERE l.linked_document_id=?1", "i", doc_id);
    first = 1;
    while (ls && sqlite3_step(ls) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"id\":%lld,\"title\":", sqlite3_column_int64(ls, 0));
        sb_jstr(&out, ctext(ls, 1));
        sb_puts(&out, ",\"class_name\":");
        sb_jstr(&out, ctext(ls, 2));
        sb_puts(&out, ",\"direction\":");
        sb_jstr(&out, ctext(ls, 3));
        sb_puts(&out, "}");
    }
    if (ls) sqlite3_finalize(ls);
    sb_puts(&out, "]");

    /* folder placements per group and/or private user hierarchy */
    sb_puts(&out, ",\"folders\":[");
    sqlite3_stmt *fs = dbq(
        "SELECT IFNULL(f.group_id,0),IFNULL(g.name,''),f.id,f.name,"
        " IFNULL(f.user_id,0),IFNULL(uu.username,'')"
        " FROM doc_folders df JOIN folders f ON f.id=df.folder_id"
        " LEFT JOIN ugroups g ON g.id=f.group_id"
        " LEFT JOIN users uu ON uu.id=f.user_id"
        " WHERE df.document_id=? ORDER BY g.name, uu.username", "i", doc_id);
    first = 1;
    while (fs && sqlite3_step(fs) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        long gid = (long)sqlite3_column_int64(fs, 0);
        if (gid) {
            sb_printf(&out, "{\"group_id\":%lld,\"group_name\":", sqlite3_column_int64(fs, 0));
            sb_jstr(&out, ctext(fs, 1));
        } else {
            sb_printf(&out, "{\"user_id\":%lld,\"user_name\":", sqlite3_column_int64(fs, 4));
            sb_jstr(&out, ctext(fs, 5));
        }
        sb_printf(&out, ",\"folder_id\":%lld,\"folder_name\":", sqlite3_column_int64(fs, 2));
        sb_jstr(&out, ctext(fs, 3));
        sb_puts(&out, "}");
    }
    if (fs) sqlite3_finalize(fs);
    sb_puts(&out, "]");

    /* workflows applicable to the document's class */
    sb_puts(&out, ",\"workflows\":");
    append_applicable_workflows(&out, cid);

    /* workflow instances with steps */
    sb_puts(&out, ",\"instances\":[");
    sqlite3_stmt *is = dbq(
        "SELECT i.id,i.name,i.status,i.started_at,IFNULL(u.username,'')"
        " FROM wf_instances i LEFT JOIN users u ON u.id=i.started_by"
        " WHERE i.document_id=? ORDER BY i.id DESC", "i", doc_id);
    first = 1;
    while (is && sqlite3_step(is) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        long iid = (long)sqlite3_column_int64(is, 0);
        sb_printf(&out, "{\"id\":%ld,\"name\":", iid);
        sb_jstr(&out, ctext(is, 1));
        sb_puts(&out, ",\"status\":");
        sb_jstr(&out, ctext(is, 2));
        sb_puts(&out, ",\"started_at\":");
        sb_jstr(&out, ctext(is, 3));
        sb_puts(&out, ",\"started_by\":");
        sb_jstr(&out, ctext(is, 4));
        /* steps sharing the lowest pending stage are all "current" (parallel) */
        long minstage = db_scalar(-1,
            "SELECT MIN(stage) FROM wf_steps WHERE instance_id=? AND status='pending'",
            "i", iid);
        int active = !strcmp(ctext(is, 2), "active");
        sb_puts(&out, ",\"steps\":[");
        sqlite3_stmt *ss = dbq(
            "SELECT s.idx,s.name,s.group_name,IFNULL(s.description,''),s.status,"
            " IFNULL(u.username,''),IFNULL(s.completed_at,''),s.requires_link,"
            " s.linked_document_id,IFNULL(ld.title,''),s.stage,IFNULL(s.back_to,'')"
            " FROM wf_steps s LEFT JOIN users u ON u.id=s.completed_by"
            " LEFT JOIN documents ld ON ld.id=s.linked_document_id"
            " WHERE s.instance_id=? ORDER BY s.idx", "i", iid);
        int sfirst = 1;
        while (ss && sqlite3_step(ss) == SQLITE_ROW) {
            if (!sfirst) sb_puts(&out, ",");
            sfirst = 0;
            const char *status = ctext(ss, 4);
            long stage = (long)sqlite3_column_int64(ss, 10);
            int is_current = active && stage == minstage && !strcmp(status, "pending");
            int can_complete = is_current &&
                (u->is_admin || user_in_group_name(u->id, ctext(ss, 2)));
            sb_printf(&out, "{\"idx\":%lld,\"name\":", sqlite3_column_int64(ss, 0));
            sb_jstr(&out, ctext(ss, 1));
            sb_puts(&out, ",\"group\":");
            sb_jstr(&out, ctext(ss, 2));
            sb_puts(&out, ",\"description\":");
            sb_jstr(&out, ctext(ss, 3));
            sb_puts(&out, ",\"status\":");
            sb_jstr(&out, status);
            sb_puts(&out, ",\"completed_by\":");
            sb_jstr(&out, ctext(ss, 5));
            sb_puts(&out, ",\"completed_at\":");
            sb_jstr(&out, ctext(ss, 6));
            sb_printf(&out, ",\"stage\":%ld,\"back_to\":", stage);
            sb_jstr(&out, ctext(ss, 11));
            sb_printf(&out, ",\"requires_link\":%s", sqlite3_column_int(ss, 7) ? "true" : "false");
            if (sqlite3_column_type(ss, 8) == SQLITE_NULL)
                sb_puts(&out, ",\"linked_document_id\":null,\"linked_document_title\":null");
            else {
                sb_printf(&out, ",\"linked_document_id\":%lld,\"linked_document_title\":",
                          sqlite3_column_int64(ss, 8));
                sb_jstr(&out, ctext(ss, 9));
            }
            sb_printf(&out, ",\"current\":%s,\"can_complete\":%s}",
                      is_current ? "true" : "false", can_complete ? "true" : "false");
        }
        if (ss) sqlite3_finalize(ss);
        sb_puts(&out, "]}");
    }
    if (is) sqlite3_finalize(is);
    sb_puts(&out, "]}");
    http_send_json(fd, 200, &out);
}

void h_document_update(http_req *r, int fd, user_t *u, long doc_id)
{
    long cid = doc_class(doc_id);
    if (!cid) { http_err(fd, 404, "document not found"); return; }
    if (!class_access(u, cid)) { http_err(fd, 403, "no access to this document"); return; }
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    const char *title = jstr(jget(b, "title"), "");
    jnode *attrs = jget(b, "attrs");
    char attr_err[256];
    if (!validate_doc_attrs(attrs, cid, attr_err, sizeof attr_err)) {
        jfree(b);
        http_err(fd, 400, attr_err);
        return;
    }
    if (title[0])
        db_run("UPDATE documents SET title=? WHERE id=?", "si", title, doc_id);
    if (attrs && attrs->type == J_OBJ) {
        for (int i = 0; i < attrs->n; i++) {
            long aid = atol(attrs->keys[i]);
            const char *v = jstr(attrs->items[i], "");
            if (aid > 0 && db_scalar(0,
                "WITH RECURSIVE anc(id) AS ("
                "  SELECT ?1 UNION SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
                "  WHERE c.parent_id IS NOT NULL)"
                " SELECT COUNT(*) FROM class_attrs WHERE id=?2"
                " AND class_id IN (SELECT id FROM anc)", "ii", cid, aid)) {
                db_run("INSERT INTO doc_attrs(document_id,attr_id,value) VALUES(?,?,?)"
                       " ON CONFLICT(document_id,attr_id) DO UPDATE SET value=excluded.value",
                       "iis", doc_id, aid, v);
            }
        }
    }
    jfree(b);
    auto_start_workflows(doc_id, cid, u, WF_EVENT_ATTRS);
    http_json(fd, 200, "{\"ok\":true}");
}

void h_document_delete(int fd, user_t *u, long doc_id)
{
    long cid = doc_class(doc_id);
    if (!cid) { http_err(fd, 404, "document not found"); return; }
    if (!u->is_admin) { http_err(fd, 403, "only administrators can delete documents"); return; }
    sqlite3_stmt *vs = dbq("SELECT path FROM doc_versions WHERE document_id=?", "i", doc_id);
    while (vs && sqlite3_step(vs) == SQLITE_ROW)
        remove(ctext(vs, 0));
    if (vs) sqlite3_finalize(vs);
    db_run("DELETE FROM doc_versions WHERE document_id=?", "i", doc_id);
    db_run("DELETE FROM doc_attrs WHERE document_id=?", "i", doc_id);
    db_run("DELETE FROM wf_steps WHERE instance_id IN"
           " (SELECT id FROM wf_instances WHERE document_id=?)", "i", doc_id);
    db_run("DELETE FROM wf_instances WHERE document_id=?", "i", doc_id);
    db_run("DELETE FROM doc_links WHERE document_id=? OR linked_document_id=?",
           "ii", doc_id, doc_id);
    db_run("DELETE FROM doc_folders WHERE document_id=?", "i", doc_id);
    db_run("DELETE FROM doc_content WHERE document_id=?", "i", doc_id);
    db_run("DELETE FROM documents WHERE id=?", "i", doc_id);
    http_json(fd, 200, "{\"ok\":true}");
}

void h_version_upload(http_req *r, int fd, user_t *u, long doc_id)
{
    long cid = doc_class(doc_id);
    if (!cid) { http_err(fd, 404, "document not found"); return; }
    if (!class_access(u, cid)) { http_err(fd, 403, "no access to this document"); return; }
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    char err[256];
    int version = store_version(doc_id, b, u->id, err, sizeof err);
    jfree(b);
    if (version < 0) { http_err(fd, 400, err); return; }
    char *title = db_scalar_str("SELECT title FROM documents WHERE id=?", "i", doc_id);
    sbuf msg;
    sb_init(&msg);
    sb_printf(&msg, "New version %d of \"%s\" uploaded by %s",
              version, title ? title : "?", u->username);
    notify_subscribers(cid, u->id, doc_id, msg.data);
    sb_free(&msg);
    free(title);
    auto_start_workflows(doc_id, cid, u, WF_EVENT_UPLOAD);
    http_json(fd, 201, "{\"version\":%d}", version);
}

void h_version_download(int fd, user_t *u, long doc_id, long version)
{
    long cid = doc_class(doc_id);
    if (!cid) { http_err(fd, 404, "document not found"); return; }
    if (!class_access(u, cid)) { http_err(fd, 403, "no access to this document"); return; }
    sqlite3_stmt *st = dbq(
        "SELECT path,filename FROM doc_versions WHERE document_id=? AND version=?",
        "ii", doc_id, version);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        http_err(fd, 404, "version not found");
        return;
    }
    char path[1024], fname[256];
    snprintf(path, sizeof path, "%s", ctext(st, 0));
    snprintf(fname, sizeof fname, "%s", ctext(st, 1));
    sqlite3_finalize(st);
    FILE *f = fopen(path, "rb");
    if (!f) { http_err(fd, 404, "stored file is missing"); return; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    char extra[512];
    snprintf(extra, sizeof extra, "Content-Disposition: attachment; filename=\"%s\"\r\n", fname);
    http_send(fd, 200, "application/octet-stream", buf, got, extra);
    free(buf);
}
