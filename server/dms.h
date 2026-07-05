#ifndef DMS_H
#define DMS_H

#include <stddef.h>
#include <stdarg.h>
#include <sqlite3.h>

/* ---------------- util ---------------- */

typedef struct {
    char  *data;
    size_t len, cap;
} sbuf;

void sb_init(sbuf *b);
void sb_free(sbuf *b);
void sb_append(sbuf *b, const char *s, size_t n);
void sb_puts(sbuf *b, const char *s);
void sb_printf(sbuf *b, const char *fmt, ...);
/* append a JSON string literal (with surrounding quotes, escaped); NULL -> null */
void sb_jstr(sbuf *b, const char *s);

void sha256_hex(const void *data, size_t len, char out[65]);
void rand_hex(char *out, size_t nbytes); /* out must hold 2*nbytes+1 */
unsigned char *b64_decode(const char *in, size_t *outlen);

/* ---------------- json ---------------- */

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;

typedef struct jnode {
    jtype  type;
    double num;
    int    boolean;
    char  *str;
    struct jnode **items; /* arr + obj values */
    char         **keys;  /* obj keys */
    int    n;
} jnode;

jnode *jparse(const char *s, size_t len);
void   jfree(jnode *n);
jnode *jget(jnode *obj, const char *key);
const char *jstr(jnode *n, const char *def);
double jnum(jnode *n, double def);
int    jbool(jnode *n, int def);
long   jlong(jnode *n, long def);

/* ---------------- db ---------------- */

extern sqlite3 *DB;

int  db_init(const char *path);
/* fmt: 'i' -> long, 's' -> const char* (may be NULL -> bind null) */
sqlite3_stmt *dbq(const char *sql, const char *fmt, ...);
long db_scalar(long def, const char *sql, const char *fmt, ...);
char *db_scalar_str(const char *sql, const char *fmt, ...); /* malloc'd or NULL */
int  db_run(const char *sql, const char *fmt, ...); /* returns changes, -1 on error */
/* column text safe for NULL */
const char *ctext(sqlite3_stmt *st, int col);

/* ---------------- workflow DSL ---------------- */

#define WF_MAX_STEPS 64
#define WF_MAX_CONDS 16

typedef struct {
    char name[128];
    char group[128];
    char desc[256];
    int  requires_link; /* completing this step requires linking another document */
    int  stage;         /* steps sharing a stage run in parallel */
    char back[128];     /* completer may send the workflow back to this step */
} wf_step;

typedef struct {
    char attr[128];
    char value[256];
} wf_cond;

typedef struct {
    char    title[128];      /* from the optional `workflow "..."` header */
    char    class_name[128]; /* `class "..."` binding; empty = any class */
    int     on_upload;       /* `autostart "upload"` */
    wf_cond conds[WF_MAX_CONDS]; /* `autostart "attribute" { ... }` (OR-ed) */
    int     nconds;
    wf_step steps[WF_MAX_STEPS];
    int     nsteps;
} wf_def;

/* returns 0, or -1 with message in err */
int wf_parse(const char *script, wf_def *def, char *err, size_t errsz);

/* the downloadable DSL documentation (markdown) */
extern const char WF_DSL_DOC[];

/* ---------------- OpenAPI documentation ---------------- */

extern const char OPENAPI_JSON[];
extern const char API_DOCS_HTML[];

/* ---------------- content search index ---------------- */

/* extract searchable text from the stored file and index it */
void search_index_version(long version_id, long document_id, const char *path);
/* index stored versions that predate the content index */
void search_reindex_missing(void);

/* ---------------- http ---------------- */

typedef struct {
    char   method[8];
    char   path[1024];
    char   query[1024];
    char   token[128];
    char  *body;
    size_t body_len;
} http_req;

typedef void (*http_handler)(http_req *r, int fd);

int  http_serve(int port, http_handler h);
void http_send(int fd, int status, const char *ctype, const void *body, size_t len,
               const char *extra_headers);
void http_send_json(int fd, int status, sbuf *b); /* frees b */
void http_json(int fd, int status, const char *fmt, ...);
void http_err(int fd, int status, const char *msg);
int  qparam(http_req *r, const char *key, char *out, size_t outsz);

/* ---------------- api ---------------- */

extern char FILES_DIR[512];
extern char WEB_DIR[512];

void api_route(http_req *r, int fd);

#endif
