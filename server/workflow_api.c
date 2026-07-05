#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- workflow applicability & JSON rendering ---------------- */

/* does a workflow with the given class binding apply to documents of class_id?
 * Empty binding = applies to any class; otherwise the bound class must be
 * class_id itself or one of its ancestors. */
static int wf_applies_to_class(const char *wf_class, long class_id)
{
    if (!wf_class || !wf_class[0]) return 1;
    return db_scalar(0,
        "WITH RECURSIVE anc(id) AS ("
        "  SELECT ?1 UNION"
        "  SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
        "   WHERE c.parent_id IS NOT NULL)"
        " SELECT COUNT(*) FROM classes WHERE id IN (SELECT id FROM anc) AND name=?2",
        "is", class_id, wf_class) > 0;
}

/* append parsed workflow info (steps + triggers) to a JSON object body */
static void append_wf_def_json(sbuf *b, const char *script)
{
    wf_def def;
    char err[256];
    if (wf_parse(script, &def, err, sizeof err) < 0) memset(&def, 0, sizeof def);
    sb_puts(b, ",\"title\":");
    sb_jstr(b, def.title);
    sb_printf(b, ",\"autostart_upload\":%s,\"autostart_conds\":[",
              def.on_upload ? "true" : "false");
    for (int i = 0; i < def.nconds; i++) {
        if (i) sb_puts(b, ",");
        sb_puts(b, "{\"attribute\":");
        sb_jstr(b, def.conds[i].attr);
        sb_puts(b, ",\"equals\":");
        sb_jstr(b, def.conds[i].value);
        sb_puts(b, "}");
    }
    sb_puts(b, "],\"steps\":[");
    for (int i = 0; i < def.nsteps; i++) {
        if (i) sb_puts(b, ",");
        sb_puts(b, "{\"name\":");
        sb_jstr(b, def.steps[i].name);
        sb_puts(b, ",\"group\":");
        sb_jstr(b, def.steps[i].group);
        sb_puts(b, ",\"description\":");
        sb_jstr(b, def.steps[i].desc);
        sb_printf(b, ",\"requires_link\":%s,\"stage\":%d,\"back\":",
                  def.steps[i].requires_link ? "true" : "false", def.steps[i].stage);
        sb_jstr(b, def.steps[i].back);
        sb_puts(b, "}");
    }
    sb_puts(b, "]");
}

/* append the workflows applicable to documents of class_id as a JSON array */
void append_applicable_workflows(sbuf *b, long class_id)
{
    sqlite3_stmt *st = dbq("SELECT id,name,class_name FROM workflows ORDER BY name", NULL);
    sb_puts(b, "[");
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!wf_applies_to_class(ctext(st, 2), class_id)) continue;
        if (!first) sb_puts(b, ",");
        first = 0;
        sb_printf(b, "{\"id\":%lld,\"name\":", sqlite3_column_int64(st, 0));
        sb_jstr(b, ctext(st, 1));
        sb_puts(b, ",\"class_name\":");
        sb_jstr(b, ctext(st, 2));
        sb_puts(b, "}");
    }
    if (st) sqlite3_finalize(st);
    sb_puts(b, "]");
}

/* ---------------- workflow engine ---------------- */

/* create an instance of workflow wf_id on doc_id; returns instance id or -1 */
static long start_instance(long doc_id, long wf_id, user_t *u, int automatic,
                           char *errmsg, size_t errsz)
{
    char *script = db_scalar_str("SELECT script FROM workflows WHERE id=?", "i", wf_id);
    char *wname = db_scalar_str("SELECT name FROM workflows WHERE id=?", "i", wf_id);
    wf_def def;
    char err[256];
    int rc = wf_parse(script ? script : "", &def, err, sizeof err);
    free(script);
    if (rc < 0) {
        snprintf(errmsg, errsz, "workflow script is invalid: %s", err);
        free(wname);
        return -1;
    }
    db_run("INSERT INTO wf_instances(document_id,workflow_id,name,started_by)"
           " VALUES(?,?,?,?)", "iisi", doc_id, wf_id, wname ? wname : "workflow", u->id);
    long iid = (long)sqlite3_last_insert_rowid(DB);
    for (int i = 0; i < def.nsteps; i++)
        db_run("INSERT INTO wf_steps(instance_id,idx,name,group_name,description,requires_link,"
               "stage,back_to) VALUES(?,?,?,?,?,?,?,?)", "iisssiis", iid, (long)i,
               def.steps[i].name, def.steps[i].group, def.steps[i].desc,
               (long)def.steps[i].requires_link, (long)def.steps[i].stage, def.steps[i].back);
    char *title = db_scalar_str("SELECT title FROM documents WHERE id=?", "i", doc_id);
    long cid = db_scalar(0, "SELECT class_id FROM documents WHERE id=?", "i", doc_id);
    sbuf msg;
    sb_init(&msg);
    if (automatic)
        sb_printf(&msg, "Workflow \"%s\" automatically started on \"%s\"",
                  wname ? wname : "?", title ? title : "?");
    else
        sb_printf(&msg, "Workflow \"%s\" started on \"%s\" by %s",
                  wname ? wname : "?", title ? title : "?", u->username);
    notify_subscribers(cid, automatic ? 0 : u->id, doc_id, msg.data);
    sb_free(&msg);
    free(title);
    free(wname);
    return iid;
}

/* start all workflows whose autostart triggers match the event on doc_id */
void auto_start_workflows(long doc_id, long cid, user_t *u, int event)
{
    sqlite3_stmt *st = dbq("SELECT id,script,class_name FROM workflows", NULL);
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        long wf_id = (long)sqlite3_column_int64(st, 0);
        if (!wf_applies_to_class(ctext(st, 2), cid)) continue;
        wf_def def;
        char err[256];
        if (wf_parse(ctext(st, 1), &def, err, sizeof err) < 0) continue;
        int fire = 0;
        if (event == WF_EVENT_UPLOAD && def.on_upload) {
            /* re-fires per upload, but never while still running */
            fire = !db_scalar(0, "SELECT COUNT(*) FROM wf_instances"
                                 " WHERE document_id=? AND workflow_id=? AND status='active'",
                              "ii", doc_id, wf_id);
        } else if (event == WF_EVENT_ATTRS && def.nconds) {
            for (int i = 0; i < def.nconds && !fire; i++)
                fire = db_scalar(0,
                    "SELECT COUNT(*) FROM doc_attrs da JOIN class_attrs ca ON ca.id=da.attr_id"
                    " WHERE da.document_id=? AND ca.name=? AND da.value=?",
                    "iss", doc_id, def.conds[i].attr, def.conds[i].value) > 0;
            /* an attribute trigger fires at most once per document */
            if (fire && db_scalar(0, "SELECT COUNT(*) FROM wf_instances"
                                     " WHERE document_id=? AND workflow_id=?",
                                  "ii", doc_id, wf_id))
                fire = 0;
        }
        if (fire) {
            char e[256];
            start_instance(doc_id, wf_id, u, 1, e, sizeof e);
        }
    }
    if (st) sqlite3_finalize(st);
}

/* ---------------- workflows (standalone entities) ---------------- */

void h_workflows_list(int fd)
{
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "[");
    sqlite3_stmt *st = dbq(
        "SELECT w.id,w.name,w.script,w.class_name,"
        " (SELECT COUNT(*) FROM wf_instances WHERE workflow_id=w.id)"
        " FROM workflows w ORDER BY w.name", NULL);
    int first = 1;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        if (!first) sb_puts(&out, ",");
        first = 0;
        sb_printf(&out, "{\"id\":%lld,\"name\":", sqlite3_column_int64(st, 0));
        sb_jstr(&out, ctext(st, 1));
        sb_puts(&out, ",\"class_name\":");
        sb_jstr(&out, ctext(st, 3));
        sb_printf(&out, ",\"instance_count\":%lld", sqlite3_column_int64(st, 4));
        append_wf_def_json(&out, ctext(st, 2));
        sb_puts(&out, "}");
    }
    if (st) sqlite3_finalize(st);
    sb_puts(&out, "]");
    http_send_json(fd, 200, &out);
}

void h_workflow_get(int fd, long wid)
{
    sqlite3_stmt *st = dbq("SELECT id,name,script,class_name FROM workflows WHERE id=?",
                           "i", wid);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        http_err(fd, 404, "workflow not found");
        return;
    }
    sbuf out;
    sb_init(&out);
    sb_printf(&out, "{\"id\":%ld,\"name\":", wid);
    sb_jstr(&out, ctext(st, 1));
    sb_puts(&out, ",\"script\":");
    sb_jstr(&out, ctext(st, 2));
    sb_puts(&out, ",\"class_name\":");
    sb_jstr(&out, ctext(st, 3));
    append_wf_def_json(&out, ctext(st, 2));
    sb_puts(&out, "}");
    sqlite3_finalize(st);
    http_send_json(fd, 200, &out);
}

/* shared by create + update; wid==0 means create */
void h_workflow_save(http_req *r, int fd, user_t *u, long wid)
{
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    const char *name = jstr(jget(b, "name"), "");
    const char *script = jstr(jget(b, "script"), "");
    if (!name[0]) { jfree(b); http_err(fd, 400, "workflow name is required"); return; }

    wf_def def;
    char err[256];
    if (wf_parse(script, &def, err, sizeof err) < 0) {
        http_err(fd, 400, err);
        jfree(b);
        return;
    }
    if (def.class_name[0] &&
        !db_scalar(0, "SELECT COUNT(*) FROM classes WHERE name=?", "s", def.class_name)) {
        sbuf e;
        sb_init(&e);
        sb_printf(&e, "class \"%s\" does not exist", def.class_name);
        http_err(fd, 400, e.data);
        sb_free(&e);
        jfree(b);
        return;
    }
    long dup = db_scalar(0, "SELECT id FROM workflows WHERE name=?", "s", name);
    if (dup && dup != wid) {
        jfree(b);
        http_err(fd, 409, "a workflow with this name already exists");
        return;
    }
    if (!wid) {
        db_run("INSERT INTO workflows(name,script,class_name,created_by) VALUES(?,?,?,?)",
               "sssi", name, script, def.class_name, u->id);
        wid = (long)sqlite3_last_insert_rowid(DB);
    } else {
        db_run("UPDATE workflows SET name=?,script=?,class_name=? WHERE id=?",
               "sssi", name, script, def.class_name, wid);
    }
    jfree(b);
    http_json(fd, 200, "{\"id\":%ld}", wid);
}

void h_workflow_delete(int fd, long wid)
{
    if (!db_run("DELETE FROM workflows WHERE id=?", "i", wid)) {
        http_err(fd, 404, "workflow not found");
        return;
    }
    /* running/finished instances keep their copied steps, just unlink them */
    db_run("UPDATE wf_instances SET workflow_id=NULL WHERE workflow_id=?", "i", wid);
    http_json(fd, 200, "{\"ok\":true}");
}

void h_dsl_doc(int fd)
{
    http_send(fd, 200, "text/markdown; charset=utf-8", WF_DSL_DOC, strlen(WF_DSL_DOC),
              "Content-Disposition: attachment; filename=\"workflow-dsl.md\"\r\n");
}

/* ---------------- workflow execution ---------------- */

void h_workflow_start(int fd, user_t *u, long doc_id, long wf_id)
{
    long cid = doc_class(doc_id);
    if (!cid) { http_err(fd, 404, "document not found"); return; }
    if (!class_access(u, cid)) { http_err(fd, 403, "no access to this document"); return; }
    char *wf_class = db_scalar_str("SELECT class_name FROM workflows WHERE id=?", "i", wf_id);
    if (db_scalar(0, "SELECT COUNT(*) FROM workflows WHERE id=?", "i", wf_id) == 0) {
        free(wf_class);
        http_err(fd, 404, "workflow not found");
        return;
    }
    if (!wf_applies_to_class(wf_class, cid)) {
        free(wf_class);
        http_err(fd, 404, "workflow is not applicable to this document's class");
        return;
    }
    free(wf_class);
    char err[256];
    long iid = start_instance(doc_id, wf_id, u, 0, err, sizeof err);
    if (iid < 0) { http_err(fd, 400, err); return; }
    http_json(fd, 201, "{\"instance_id\":%ld}", iid);
}

void h_step_complete(http_req *r, int fd, user_t *u, long iid)
{
    long doc_id = db_scalar(0, "SELECT document_id FROM wf_instances WHERE id=?", "i", iid);
    if (!doc_id) { http_err(fd, 404, "workflow instance not found"); return; }
    long cid = doc_class(doc_id);
    if (!class_access(u, cid)) { http_err(fd, 403, "no access to this document"); return; }
    char *status = db_scalar_str("SELECT status FROM wf_instances WHERE id=?", "i", iid);
    if (!status || strcmp(status, "active")) {
        free(status);
        http_err(fd, 409, "workflow instance is not active");
        return;
    }
    free(status);
    jnode *b = jparse(r->body, r->body_len);
    long link_id = jlong(jget(b, "link_document_id"), 0);
    long want_idx = jlong(jget(b, "step_idx"), -1);
    int go_back = jbool(jget(b, "back"), 0);
    jfree(b);

    /* the current steps are the pending ones on the lowest pending stage —
     * a stage holds one step (sequential) or several (parallel block) */
    long minstage = db_scalar(-1,
        "SELECT MIN(stage) FROM wf_steps WHERE instance_id=? AND status='pending'", "i", iid);
    if (minstage < 0) { http_err(fd, 409, "no pending steps"); return; }
    sqlite3_stmt *st;
    if (want_idx >= 0)
        st = dbq("SELECT id,name,group_name,requires_link,idx,IFNULL(back_to,'')"
                 " FROM wf_steps WHERE instance_id=? AND status='pending'"
                 " AND stage=? AND idx=?", "iii", iid, minstage, want_idx);
    else
        st = dbq("SELECT id,name,group_name,requires_link,idx,IFNULL(back_to,'')"
                 " FROM wf_steps WHERE instance_id=? AND status='pending'"
                 " AND stage=? ORDER BY idx LIMIT 1", "ii", iid, minstage);
    if (!st || sqlite3_step(st) != SQLITE_ROW) {
        if (st) sqlite3_finalize(st);
        http_err(fd, want_idx >= 0 ? 400 : 409,
                 want_idx >= 0 ? "this step is not currently completable" : "no pending steps");
        return;
    }
    long step_id = (long)sqlite3_column_int64(st, 0);
    long step_idx = (long)sqlite3_column_int64(st, 4);
    char sname[128], sgroup[128], sback[128];
    snprintf(sname, sizeof sname, "%s", ctext(st, 1));
    snprintf(sgroup, sizeof sgroup, "%s", ctext(st, 2));
    snprintf(sback, sizeof sback, "%s", ctext(st, 5));
    int requires_link = sqlite3_column_int(st, 3);
    sqlite3_finalize(st);
    if (!u->is_admin && !user_in_group_name(u->id, sgroup)) {
        sbuf e;
        sb_init(&e);
        sb_printf(&e, "this step must be completed by a member of group \"%s\"", sgroup);
        http_err(fd, 403, e.data);
        sb_free(&e);
        return;
    }

    /* BPM loop-back: instead of completing, send the workflow back */
    if (go_back) {
        if (!sback[0]) {
            http_err(fd, 400, "this step does not allow sending the workflow back");
            return;
        }
        long target_idx = db_scalar(-1,
            "SELECT MIN(idx) FROM wf_steps WHERE instance_id=? AND name=? AND idx<?",
            "isi", iid, sback, step_idx);
        if (target_idx < 0) { http_err(fd, 409, "back target step not found"); return; }
        db_run("UPDATE wf_steps SET status='pending',completed_by=NULL,completed_at=NULL,"
               "linked_document_id=NULL WHERE instance_id=? AND idx>=?", "ii", iid, target_idx);
        char *title = db_scalar_str("SELECT title FROM documents WHERE id=?", "i", doc_id);
        char *iname = db_scalar_str("SELECT name FROM wf_instances WHERE id=?", "i", iid);
        sbuf msg;
        sb_init(&msg);
        sb_printf(&msg, "Workflow \"%s\" on \"%s\" sent back to step \"%s\" by %s",
                  iname ? iname : "?", title ? title : "?", sback, u->username);
        notify_subscribers(cid, u->id, doc_id, msg.data);
        sb_free(&msg);
        free(title);
        free(iname);
        http_json(fd, 200, "{\"ok\":true,\"back_to_idx\":%ld}", target_idx);
        return;
    }

    if (requires_link) {
        if (!link_id) {
            http_err(fd, 400, "this step requires linking a document"
                              " (provide link_document_id)");
            return;
        }
        if (link_id == doc_id) {
            http_err(fd, 400, "a document cannot be linked to itself");
            return;
        }
        long link_cid = doc_class(link_id);
        if (!link_cid) { http_err(fd, 404, "linked document not found"); return; }
        if (!class_access(u, link_cid)) {
            http_err(fd, 403, "no access to the linked document");
            return;
        }
        db_run("INSERT OR IGNORE INTO doc_links(document_id,linked_document_id,created_by)"
               " VALUES(?,?,?)", "iii", doc_id, link_id, u->id);
        db_run("UPDATE wf_steps SET linked_document_id=? WHERE id=?", "ii", link_id, step_id);
    }

    db_run("UPDATE wf_steps SET status='done',completed_by=?,"
           "completed_at=datetime('now') WHERE id=?", "ii", u->id, step_id);
    long remaining = db_scalar(0,
        "SELECT COUNT(*) FROM wf_steps WHERE instance_id=? AND status='pending'", "i", iid);
    char *title = db_scalar_str("SELECT title FROM documents WHERE id=?", "i", doc_id);
    char *iname = db_scalar_str("SELECT name FROM wf_instances WHERE id=?", "i", iid);
    sbuf msg;
    sb_init(&msg);
    if (remaining == 0) {
        db_run("UPDATE wf_instances SET status='completed' WHERE id=?", "i", iid);
        sb_printf(&msg, "Workflow \"%s\" on \"%s\" completed (last step \"%s\" by %s)",
                  iname ? iname : "?", title ? title : "?", sname, u->username);
    } else {
        sb_printf(&msg, "Step \"%s\" of workflow \"%s\" on \"%s\" completed by %s",
                  sname, iname ? iname : "?", title ? title : "?", u->username);
    }
    notify_subscribers(cid, u->id, doc_id, msg.data);
    sb_free(&msg);
    free(title);
    free(iname);
    http_json(fd, 200, "{\"ok\":true,\"remaining\":%ld}", remaining);
}

/* look up instance -> document, check access; returns doc_id or 0 (error sent) */
static long instance_doc_checked(int fd, user_t *u, long iid, long *cid_out)
{
    long doc_id = db_scalar(0, "SELECT document_id FROM wf_instances WHERE id=?", "i", iid);
    if (!doc_id) { http_err(fd, 404, "workflow instance not found"); return 0; }
    long cid = doc_class(doc_id);
    if (!class_access(u, cid)) { http_err(fd, 403, "no access to this document"); return 0; }
    if (cid_out) *cid_out = cid;
    return doc_id;
}

static void notify_instance_event(long iid, long doc_id, long cid, user_t *u, const char *verb)
{
    char *title = db_scalar_str("SELECT title FROM documents WHERE id=?", "i", doc_id);
    char *iname = db_scalar_str("SELECT name FROM wf_instances WHERE id=?", "i", iid);
    sbuf msg;
    sb_init(&msg);
    sb_printf(&msg, "Workflow \"%s\" on \"%s\" %s by %s",
              iname ? iname : "?", title ? title : "?", verb, u->username);
    notify_subscribers(cid, u->id, doc_id, msg.data);
    sb_free(&msg);
    free(title);
    free(iname);
}

void h_instance_cancel(int fd, user_t *u, long iid)
{
    long cid = 0;
    long doc_id = instance_doc_checked(fd, u, iid, &cid);
    if (!doc_id) return;
    char *status = db_scalar_str("SELECT status FROM wf_instances WHERE id=?", "i", iid);
    int active = status && !strcmp(status, "active");
    free(status);
    if (!active) { http_err(fd, 409, "workflow instance is not active"); return; }
    notify_instance_event(iid, doc_id, cid, u, "cancelled");
    db_run("UPDATE wf_instances SET status='cancelled' WHERE id=?", "i", iid);
    http_json(fd, 200, "{\"ok\":true}");
}

void h_instance_restart(int fd, user_t *u, long iid)
{
    long cid = 0;
    long doc_id = instance_doc_checked(fd, u, iid, &cid);
    if (!doc_id) return;
    db_run("UPDATE wf_steps SET status='pending',completed_by=NULL,completed_at=NULL,"
           "linked_document_id=NULL WHERE instance_id=?", "i", iid);
    db_run("UPDATE wf_instances SET status='active' WHERE id=?", "i", iid);
    notify_instance_event(iid, doc_id, cid, u, "restarted");
    http_json(fd, 200, "{\"ok\":true}");
}

void h_instance_delete(int fd, user_t *u, long iid)
{
    long cid = 0;
    long doc_id = instance_doc_checked(fd, u, iid, &cid);
    if (!doc_id) return;
    long starter = db_scalar(0, "SELECT IFNULL(started_by,0) FROM wf_instances WHERE id=?",
                             "i", iid);
    if (!u->is_admin && starter != u->id) {
        http_err(fd, 403, "only administrators or the user who started the instance may delete it");
        return;
    }
    notify_instance_event(iid, doc_id, cid, u, "deleted");
    db_run("DELETE FROM wf_steps WHERE instance_id=?", "i", iid);
    db_run("DELETE FROM wf_instances WHERE id=?", "i", iid);
    http_json(fd, 200, "{\"ok\":true}");
}
