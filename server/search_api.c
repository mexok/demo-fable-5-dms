#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* ---------------- document search ---------------- */

#define SEARCH_MAX_CONDS 32
#define SEARCH_MAX_TERMS 16

typedef struct { long id; double score; char *json; } hit_t;

static int hit_cmp(const void *a, const void *b)
{
    const hit_t *x = a, *y = b;
    if (x->score != y->score) return x->score < y->score ? 1 : -1;
    return x->id < y->id ? 1 : -1;
}

static char *lc_dup(const char *s)
{
    char *d = strdup(s ? s : "");
    for (char *p = d; *p; p++) *p = (char)tolower((unsigned char)*p);
    return d;
}

/* evaluate a single filter condition against a document */
static int cond_match(jnode *c, long doc_id, long cid,
                      const char *creator, const char *created_at)
{
    const char *type = jstr(jget(c, "type"), "");
    if (!strcmp(type, "class")) {
        long want = jlong(jget(c, "class_id"), 0);
        if (!want) return 0;
        if (want == cid) return 1;
        /* documents of subclasses match a filter on the parent class */
        return db_scalar(0,
            "WITH RECURSIVE anc(id) AS ("
            "  SELECT ?1 UNION SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
            "  WHERE c.parent_id IS NOT NULL)"
            " SELECT COUNT(*) FROM anc WHERE id=?2", "ii", cid, want) > 0;
    }
    if (!strcmp(type, "attr")) {
        const char *name = jstr(jget(c, "name"), "");
        const char *value = jstr(jget(c, "value"), "");
        const char *op = jstr(jget(c, "op"), "contains");
        if (!name[0]) return 0;
        if (!strcmp(op, "equals"))
            return db_scalar(0,
                "SELECT COUNT(*) FROM doc_attrs da JOIN class_attrs ca ON ca.id=da.attr_id"
                " WHERE da.document_id=? AND lower(ca.name)=lower(?)"
                " AND lower(IFNULL(da.value,''))=lower(?)", "iss", doc_id, name, value) > 0;
        return db_scalar(0,
            "SELECT COUNT(*) FROM doc_attrs da JOIN class_attrs ca ON ca.id=da.attr_id"
            " WHERE da.document_id=? AND lower(ca.name)=lower(?)"
            " AND instr(lower(IFNULL(da.value,'')), lower(?))>0", "iss", doc_id, name, value) > 0;
    }
    if (!strcmp(type, "created_by")) {
        char *lv = lc_dup(jstr(jget(c, "value"), ""));
        char *lc = lc_dup(creator);
        int r = lv[0] && strstr(lc, lv) != NULL;
        free(lv);
        free(lc);
        return r;
    }
    if (!strcmp(type, "created_at")) {
        const char *from = jstr(jget(c, "from"), "");
        const char *to = jstr(jget(c, "to"), "");
        if (from[0] && strcmp(created_at, from) < 0) return 0;
        if (to[0]) {
            char hi[40];
            snprintf(hi, sizeof hi, "%s~", to); /* '~' > any date char */
            if (strcmp(created_at, hi) > 0) return 0;
        }
        return 1;
    }
    if (!strcmp(type, "hierarchy")) {
        /* is the document filed anywhere in a group's or a user's folder tree?
         * every folder under a hierarchy already carries that hierarchy's
         * owner, so this is a direct doc_folders/folders lookup */
        long id = jlong(jget(c, "id"), 0);
        if (!id) return 0;
        if (!strcmp(jstr(jget(c, "scope"), "group"), "user"))
            return db_scalar(0,
                "SELECT COUNT(*) FROM doc_folders df JOIN folders f ON f.id=df.folder_id"
                " WHERE df.document_id=? AND f.user_id=?", "ii", doc_id, id) > 0;
        return db_scalar(0,
            "SELECT COUNT(*) FROM doc_folders df JOIN folders f ON f.id=df.folder_id"
            " WHERE df.document_id=? AND f.group_id=?", "ii", doc_id, id) > 0;
    }
    return 0;
}

/* relevance of one lowercase term for a document; 0 = matches nowhere */
static double term_score(const char *term, long doc_id, const char *ltitle,
                         const char *lclass, const char *lcreator, const char *created_at)
{
    double s = 0;
    if (strstr(ltitle, term)) s += 10;
    if (strstr(lclass, term)) s += 6;
    if (strstr(lcreator, term)) s += 5;
    if (strstr(created_at, term)) s += 3;
    if (db_scalar(0, "SELECT COUNT(*) FROM doc_attrs WHERE document_id=?"
                     " AND instr(lower(IFNULL(value,'')),?)>0", "is", doc_id, term))
        s += 5;
    /* file content — the latest version counts more than historic ones */
    long latest = db_scalar(0, "SELECT IFNULL(MAX(version),0) FROM doc_content"
                               " WHERE document_id=?", "i", doc_id);
    if (latest) {
        if (db_scalar(0, "SELECT COUNT(*) FROM doc_content WHERE document_id=?"
                         " AND version=? AND instr(content,?)>0", "iis", doc_id, latest, term))
            s += 4;
        if (db_scalar(0, "SELECT COUNT(*) FROM doc_content WHERE document_id=?"
                         " AND version<>? AND instr(content,?)>0", "iis", doc_id, latest, term))
            s += 2;
    }
    return s;
}

/* POST /api/documents/search
 * { "logic":"and"|"or", "query":"free text", "conditions":[
 *     {"type":"class","class_id":1},
 *     {"type":"attr","name":"Status","value":"x","op":"contains"|"equals"},
 *     {"type":"created_by","value":"alice"},
 *     {"type":"created_at","from":"2026-01-01","to":"2026-12-31"} ] }
 * Results are ordered by relevance (most relevant first). */
void h_search(http_req *r, int fd, user_t *u)
{
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    int is_or = !strcmp(jstr(jget(b, "logic"), "and"), "or");
    jnode *conds = jget(b, "conditions");
    int nconds = conds && conds->type == J_ARR ? conds->n : 0;
    if (nconds > SEARCH_MAX_CONDS) nconds = SEARCH_MAX_CONDS;

    char *qcopy = lc_dup(jstr(jget(b, "query"), ""));
    char *terms[SEARCH_MAX_TERMS];
    int nterms = 0;
    for (char *tok = strtok(qcopy, " \t\r\n"); tok && nterms < SEARCH_MAX_TERMS;
         tok = strtok(NULL, " \t\r\n"))
        if (*tok) terms[nterms++] = tok;

    hit_t *hits = NULL;
    int nhits = 0, cap = 0;
    sqlite3_stmt *st = dbq(
        "SELECT d.id,d.title,d.class_id,c.name,d.created_at,IFNULL(u.username,''),"
        " (SELECT COUNT(*) FROM doc_versions WHERE document_id=d.id)"
        " FROM documents d JOIN classes c ON c.id=d.class_id"
        " LEFT JOIN users u ON u.id=d.created_by ORDER BY d.id DESC", NULL);
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        long doc_id = (long)sqlite3_column_int64(st, 0);
        long cid = (long)sqlite3_column_int64(st, 2);
        if (!class_access(u, cid)) continue;
        const char *title = ctext(st, 1), *cname = ctext(st, 3);
        const char *created = ctext(st, 4), *creator = ctext(st, 5);

        if (nconds) {
            int ok = is_or ? 0 : 1;
            for (int i = 0; i < nconds; i++) {
                int m = cond_match(conds->items[i], doc_id, cid, creator, created);
                if (is_or && m) { ok = 1; break; }
                if (!is_or && !m) { ok = 0; break; }
            }
            if (!ok) continue;
        }

        /* every free-text term must match somewhere; the score adds up */
        double score = 0;
        char *ltitle = lc_dup(title), *lclass = lc_dup(cname), *lcreator = lc_dup(creator);
        int all = 1;
        for (int i = 0; i < nterms && all; i++) {
            double s = term_score(terms[i], doc_id, ltitle, lclass, lcreator, created);
            if (s <= 0) all = 0;
            else score += s;
        }
        free(ltitle);
        free(lclass);
        free(lcreator);
        if (!all) continue;

        sbuf j;
        sb_init(&j);
        sb_printf(&j, "{\"id\":%ld,\"title\":", doc_id);
        sb_jstr(&j, title);
        sb_printf(&j, ",\"class_id\":%ld,\"class_name\":", cid);
        sb_jstr(&j, cname);
        sb_puts(&j, ",\"created_at\":");
        sb_jstr(&j, created);
        sb_puts(&j, ",\"created_by\":");
        sb_jstr(&j, creator);
        sb_printf(&j, ",\"version_count\":%lld,\"score\":%.1f,\"content_matches\":[",
                  sqlite3_column_int64(st, 6), score);
        /* which file versions (incl. historic ones) contain the query */
        if (nterms) {
            long vers[32];
            int nvers = 0;
            for (int i = 0; i < nterms; i++) {
                sqlite3_stmt *vs = dbq("SELECT version FROM doc_content WHERE document_id=?"
                                       " AND instr(content,?)>0 ORDER BY version", "is",
                                       doc_id, terms[i]);
                while (vs && sqlite3_step(vs) == SQLITE_ROW && nvers < 32) {
                    long v = (long)sqlite3_column_int64(vs, 0);
                    int seen = 0;
                    for (int k = 0; k < nvers && !seen; k++) seen = vers[k] == v;
                    if (!seen) vers[nvers++] = v;
                }
                if (vs) sqlite3_finalize(vs);
            }
            for (int i = 0; i < nvers; i++)
                sb_printf(&j, "%s%ld", i ? "," : "", vers[i]);
        }
        sb_puts(&j, "]}");

        if (nhits == cap) {
            cap = cap ? cap * 2 : 64;
            hits = realloc(hits, (size_t)cap * sizeof *hits);
        }
        hits[nhits].id = doc_id;
        hits[nhits].score = score;
        hits[nhits].json = j.data; /* ownership moves; not sb_free'd */
        nhits++;
    }
    if (st) sqlite3_finalize(st);
    free(qcopy);
    jfree(b);

    if (nhits) qsort(hits, (size_t)nhits, sizeof *hits, hit_cmp);
    sbuf out;
    sb_init(&out);
    sb_puts(&out, "[");
    for (int i = 0; i < nhits; i++) {
        if (i) sb_puts(&out, ",");
        sb_puts(&out, hits[i].json);
        free(hits[i].json);
    }
    sb_puts(&out, "]");
    free(hits);
    http_send_json(fd, 200, &out);
}
