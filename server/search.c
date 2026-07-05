/*
 * Content search index.
 *
 * Whenever a file version is stored, its textual content is extracted
 * (best-effort: printable runs of the raw bytes, so txt/csv/md work fully
 * and formats like pdf are covered for their plain-text parts) and kept
 * lower-cased in the doc_content table. The free-form document search
 * matches against this index — including historic versions.
 */
#include "dms.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define SEARCH_MAX_TEXT (512u * 1024u)

/* keep printable ASCII (lower-cased), tabs/newlines and UTF-8 bytes;
 * collapse everything else into single spaces */
static char *extract_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    sbuf out;
    sb_init(&out);
    int last_space = 1;
    int c;
    while (out.len < SEARCH_MAX_TEXT && (c = fgetc(f)) != EOF) {
        unsigned char ch = (unsigned char)c;
        if ((ch >= 0x20 && ch < 0x7f) || ch == '\t' || ch == '\n' || ch >= 0x80) {
            char lc = (ch < 0x80) ? (char)tolower(ch) : (char)ch;
            if (lc == '\t') lc = ' ';
            if (lc == ' ' && last_space) continue;
            sb_append(&out, &lc, 1);
            last_space = (lc == ' ' || lc == '\n');
        } else if (!last_space) {
            sb_append(&out, " ", 1);
            last_space = 1;
        }
    }
    fclose(f);
    return out.data; /* caller frees */
}

void search_index_version(long version_id, long document_id, const char *path)
{
    char *text = extract_text(path);
    long version = db_scalar(1, "SELECT version FROM doc_versions WHERE id=?", "i", version_id);
    db_run("INSERT OR REPLACE INTO doc_content(version_id,document_id,version,content)"
           " VALUES(?,?,?,?)", "iiis", version_id, document_id, version, text ? text : "");
    free(text);
}

void search_reindex_missing(void)
{
    sqlite3_stmt *st = dbq(
        "SELECT v.id,v.document_id,v.path FROM doc_versions v"
        " LEFT JOIN doc_content c ON c.version_id=v.id WHERE c.version_id IS NULL", NULL);
    int n = 0;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
        search_index_version((long)sqlite3_column_int64(st, 0),
                             (long)sqlite3_column_int64(st, 1),
                             (const char *)sqlite3_column_text(st, 2));
        n++;
    }
    if (st) sqlite3_finalize(st);
    if (n) printf("Indexed %d stored file version(s) for content search\n", n);
}
