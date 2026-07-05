#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* ---------------- attribute prefill detection ---------------- */

/* find "name : value" / "name = value" on a line of the text */
static int prefill_from_lines(const char *text, const char *name, char *out, size_t outsz)
{
    size_t nlen = strlen(name);
    for (const char *line = text; line && *line; ) {
        const char *eol = strchr(line, '\n');
        const char *end = eol ? eol : line + strlen(line);
        const char *p = line;
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p + nlen < end && !strncasecmp(p, name, nlen)) {
            const char *q = p + nlen;
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            if (q < end && (*q == ':' || *q == '=')) {
                q++;
                while (q < end && (*q == ' ' || *q == '\t')) q++;
                size_t vlen = (size_t)(end - q);
                while (vlen && (q[vlen-1] == ' ' || q[vlen-1] == '\t' || q[vlen-1] == '\r'))
                    vlen--;
                if (vlen) {
                    if (vlen >= outsz) vlen = outsz - 1;
                    memcpy(out, q, vlen);
                    out[vlen] = 0;
                    return 1;
                }
            }
        }
        line = eol ? eol + 1 : NULL;
    }
    return 0;
}

/* CSV: header cell matching the attribute name -> value from the first data row */
static int prefill_from_csv(const char *text, const char *name, char *out, size_t outsz)
{
    const char *nl1 = strchr(text, '\n');
    if (!nl1) return 0;
    const char *nl2 = strchr(nl1 + 1, '\n');
    const char *end2 = nl2 ? nl2 : nl1 + 1 + strlen(nl1 + 1);
    char sep = memchr(text, ';', (size_t)(nl1 - text)) && !memchr(text, ',', (size_t)(nl1 - text))
             ? ';' : ',';
    const char *h = text, *v = nl1 + 1;
    while (h < nl1) {
        const char *he = memchr(h, sep, (size_t)(nl1 - h));
        if (!he) he = nl1;
        const char *ve = v <= end2 ? memchr(v, sep, (size_t)(end2 - v)) : NULL;
        if (!ve) ve = end2;
        /* trim the header cell */
        const char *hs = h, *hx = he;
        while (hs < hx && (*hs == ' ' || *hs == '"' || *hs == '\t')) hs++;
        while (hx > hs && (hx[-1] == ' ' || hx[-1] == '"' || hx[-1] == '\r' || hx[-1] == '\t')) hx--;
        if ((size_t)(hx - hs) == strlen(name) && !strncasecmp(hs, name, strlen(name))) {
            const char *vs = v, *vx = ve;
            while (vs < vx && (*vs == ' ' || *vs == '"' || *vs == '\t')) vs++;
            while (vx > vs && (vx[-1] == ' ' || vx[-1] == '"' || vx[-1] == '\r' || vx[-1] == '\t')) vx--;
            size_t vlen = (size_t)(vx - vs);
            if (!vlen) return 0;
            if (vlen >= outsz) vlen = outsz - 1;
            memcpy(out, vs, vlen);
            out[vlen] = 0;
            return 1;
        }
        h = he < nl1 ? he + 1 : nl1;
        v = ve < end2 ? ve + 1 : end2;
    }
    return 0;
}

/* find a date in s and normalize it to YYYY-MM-DD */
static int find_date(const char *s, char out[16])
{
    #define D(i) isdigit((unsigned char)p[i])
    for (const char *p = s; *p; p++) {
        if (D(0) && D(1) && D(2) && D(3) && p[4] == '-' &&
            D(5) && D(6) && p[7] == '-' && D(8) && D(9)) {
            snprintf(out, 16, "%.10s", p);
            return 1;
        }
    }
    for (const char *p = s; *p; p++) {
        if (D(0) && D(1) && (p[2] == '.' || p[2] == '/') && p[2] && D(3) && D(4) &&
            p[5] == p[2] && D(6) && D(7) && D(8) && D(9)) {
            snprintf(out, 16, "%.4s-%.2s-%.2s", p + 6, p + 3, p);
            return 1;
        }
    }
    #undef D
    return 0;
}

/* POST /api/prefill {class_id, filename, data} -> {"attrs":{"<attr_id>":"value"}}
 * Detects values for the class's attributes in the uploaded file so the
 * document dialog can prefill them. */
void h_prefill(http_req *r, int fd, user_t *u)
{
    jnode *b = jparse(r->body, r->body_len);
    if (!b) { http_err(fd, 400, "invalid JSON"); return; }
    long cid = jlong(jget(b, "class_id"), 0);
    const char *fname = jstr(jget(b, "filename"), "");
    const char *data = jstr(jget(b, "data"), "");
    if (!class_exists(cid)) { jfree(b); http_err(fd, 404, "class not found"); return; }
    if (!class_access(u, cid)) {
        jfree(b);
        http_err(fd, 403, "no access to this document class");
        return;
    }
    size_t rawlen = 0;
    unsigned char *raw = b64_decode(data, &rawlen);
    /* printable text (keeping line structure) for the scanners */
    sbuf text;
    sb_init(&text);
    for (size_t i = 0; i < rawlen && text.len < 256u * 1024u; i++) {
        unsigned char ch = raw[i];
        if ((ch >= 0x20 && ch < 0x7f) || ch == '\n' || ch == '\t' || ch >= 0x80)
            sb_append(&text, (const char *)&ch, 1);
    }
    free(raw);
    int is_csv = strlen(fname) > 4 && !strcasecmp(fname + strlen(fname) - 4, ".csv");

    sbuf out;
    sb_init(&out);
    sb_puts(&out, "{\"attrs\":{");
    int nfound = 0;
    sqlite3_stmt *st = dbq(
        "WITH RECURSIVE anc(id) AS ("
        "  SELECT ?1 UNION SELECT c.parent_id FROM classes c JOIN anc a ON c.id=a.id"
        "  WHERE c.parent_id IS NOT NULL)"
        " SELECT id,name,type FROM class_attrs WHERE class_id IN (SELECT id FROM anc)",
        "i", cid);
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        long aid = (long)sqlite3_column_int64(st, 0);
        const char *aname = ctext(st, 1);
        const char *atype = ctext(st, 2);
        char val[256] = "";
        int found = 0;
        if (is_csv && prefill_from_csv(text.data, aname, val, sizeof val)) found = 1;
        if (!found && prefill_from_lines(text.data, aname, val, sizeof val)) found = 1;
        if (!strcmp(atype, "date")) {
            char day[16];
            if (found && find_date(val, day)) snprintf(val, sizeof val, "%s", day);
            else if (find_date(fname, day)) { snprintf(val, sizeof val, "%s", day); found = 1; }
            else found = 0;
        } else if ((!strcmp(atype, "int") || !strcmp(atype, "uint") || !strcmp(atype, "float"))
                   && found) {
            char *endp = NULL;
            double d = strtod(val, &endp);
            if (endp == val) found = 0;
            else if (!strcmp(atype, "float")) snprintf(val, sizeof val, "%g", d);
            else snprintf(val, sizeof val, "%ld", (long)d); /* int/uint: whole numbers only */
        }
        if (!found) continue;
        sb_printf(&out, "%s\"%ld\":", nfound ? "," : "", aid);
        sb_jstr(&out, val);
        nfound++;
    }
    if (st) sqlite3_finalize(st);
    sb_free(&text);
    jfree(b);
    sb_printf(&out, "},\"count\":%d}", nfound);
    http_send_json(fd, 200, &out);
}
