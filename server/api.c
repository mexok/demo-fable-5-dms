#include "dms.h"
#include "api_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

char FILES_DIR[512] = "data/files";
char WEB_DIR[512] = "web";

/* ---------------- helpers ---------------- */

/* pattern segments: '#' matches a numeric id captured into ids[] */
static int path_match(const char *path, const char *pattern, long *ids)
{
    int ni = 0;
    const char *p = path, *q = pattern;
    while (*q) {
        if (*q == '#') {
            if (!isdigit((unsigned char)*p)) return 0;
            long v = 0;
            while (isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0');
            if (ids) ids[ni] = v;
            ni++;
            q++;
        } else {
            if (*p != *q) return 0;
            p++;
            q++;
        }
    }
    return *p == 0;
}

/* ---------------- static files ---------------- */

static void serve_static(http_req *r, int fd)
{
    const char *p = r->path;
    if (!strcmp(p, "/")) p = "/index.html";
    if (strstr(p, "..")) { http_err(fd, 400, "bad path"); return; }
    char path[1024];
    snprintf(path, sizeof path, "%s%s", WEB_DIR, p);
    FILE *f = fopen(path, "rb");
    if (!f) { http_err(fd, 404, "not found"); return; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    const char *ct = "application/octet-stream";
    const char *ext = strrchr(path, '.');
    if (ext) {
        if (!strcmp(ext, ".html")) ct = "text/html; charset=utf-8";
        else if (!strcmp(ext, ".js")) ct = "application/javascript; charset=utf-8";
        else if (!strcmp(ext, ".css")) ct = "text/css; charset=utf-8";
        else if (!strcmp(ext, ".svg")) ct = "image/svg+xml";
        else if (!strcmp(ext, ".png")) ct = "image/png";
        else if (!strcmp(ext, ".ico")) ct = "image/x-icon";
    }
    http_send(fd, 200, ct, buf, got, NULL);
    free(buf);
}

/* ---------------- router ---------------- */

#define IS(m, pat) (!strcmp(r->method, m) && path_match(r->path, pat, ids))

void api_route(http_req *r, int fd)
{
    long ids[4] = {0};

    /* OpenAPI documentation: a separate, unauthenticated path that is not
     * wired into the application itself (nothing in web/ links here) */
    if (!strcmp(r->method, "GET") && !strcmp(r->path, "/api-docs")) {
        http_send(fd, 200, "text/html; charset=utf-8", API_DOCS_HTML, strlen(API_DOCS_HTML), NULL);
        return;
    }
    if (!strcmp(r->method, "GET") && !strcmp(r->path, "/api-docs.json")) {
        http_send(fd, 200, "application/json", OPENAPI_JSON, strlen(OPENAPI_JSON), NULL);
        return;
    }

    if (strncmp(r->path, "/api/", 5) != 0) {
        if (!strcmp(r->method, "GET")) serve_static(r, fd);
        else http_err(fd, 404, "not found");
        return;
    }

    if (IS("POST", "/api/login")) { h_login(r, fd); return; }

    user_t u;
    if (auth_user(r, &u) != 0) { http_err(fd, 401, "authentication required"); return; }

    if (IS("POST", "/api/logout")) { h_logout(r, fd); return; }
    if (IS("GET", "/api/me")) {
        sbuf out;
        sb_init(&out);
        append_user_json(&out, u.id);
        http_send_json(fd, 200, &out);
        return;
    }
    if (IS("GET", "/api/me/shortcuts")) { h_shortcuts_get(fd, &u); return; }
    if (IS("PUT", "/api/me/shortcuts")) { h_shortcuts_save(r, fd, &u); return; }

    /* --- per-group document folders (membership-gated, not admin-only) --- */
    if (IS("GET", "/api/groups/#/folders")) { h_group_folders(fd, &u, ids[0]); return; }
    if (IS("POST", "/api/groups/#/folders")) { h_folder_create(r, fd, &u, ids[0]); return; }
    if (IS("PUT", "/api/folders/#")) { h_folder_update(r, fd, &u, ids[0]); return; }
    if (IS("DELETE", "/api/folders/#")) { h_folder_delete(fd, &u, ids[0]); return; }

    /* --- private per-user document folders (owner/admin write, editor read) --- */
    if (IS("GET", "/api/users/#/folders")) { h_user_folders(fd, &u, ids[0]); return; }
    if (IS("POST", "/api/users/#/folders")) { h_user_folder_create(r, fd, &u, ids[0]); return; }

    /* --- admin: users & groups --- */
    if (!strncmp(r->path, "/api/users", 10) || !strncmp(r->path, "/api/groups", 11)) {
        if (IS("GET", "/api/groups")) { h_groups_list(fd); return; } /* everyone may list groups */
        if (IS("GET", "/api/users")) {
            /* editors need the user list to configure class permissions */
            if (u.is_admin || u.is_editor) h_users_list(fd);
            else http_err(fd, 403, "not allowed");
            return;
        }
        if (!u.is_admin) { http_err(fd, 403, "administrator role required"); return; }
        if (IS("POST", "/api/users")) { h_user_create(r, fd); return; }
        if (IS("PUT", "/api/users/#")) { h_user_update(r, fd, ids[0], &u); return; }
        if (IS("DELETE", "/api/users/#")) { h_user_delete(fd, ids[0], &u); return; }
        if (IS("POST", "/api/groups")) { h_group_create(r, fd); return; }
        if (IS("DELETE", "/api/groups/#")) { h_group_delete(fd, ids[0]); return; }
        http_err(fd, 404, "not found");
        return;
    }

    /* --- classes --- */
    if (IS("GET", "/api/classes")) { h_classes_list(fd, &u); return; }
    if (IS("GET", "/api/classes/#/violations")) { h_class_violations(fd, &u, ids[0]); return; }
    if (IS("GET", "/api/classes/#")) { h_class_get(fd, &u, ids[0]); return; }
    if (IS("POST", "/api/classes") || IS("PUT", "/api/classes/#") ||
        IS("DELETE", "/api/classes/#")) {
        if (!u.is_editor && !u.is_admin) {
            http_err(fd, 403, "editor role required to manage document classes");
            return;
        }
        if (!strcmp(r->method, "POST")) h_class_save(r, fd, &u, 0);
        else if (!strcmp(r->method, "PUT")) {
            if (!class_exists(ids[0])) http_err(fd, 404, "class not found");
            else h_class_save(r, fd, &u, ids[0]);
        } else h_class_delete(fd, ids[0]);
        return;
    }

    /* --- workflows (standalone entities) --- */
    if (IS("GET", "/api/workflow-dsl.md")) { h_dsl_doc(fd); return; }
    if (IS("GET", "/api/workflows")) { h_workflows_list(fd); return; }
    if (IS("GET", "/api/workflows/#")) { h_workflow_get(fd, ids[0]); return; }
    if (IS("POST", "/api/workflows") || IS("PUT", "/api/workflows/#") ||
        IS("DELETE", "/api/workflows/#")) {
        if (!u.is_editor && !u.is_admin) {
            http_err(fd, 403, "editor role required to manage workflows");
            return;
        }
        if (!strcmp(r->method, "POST")) h_workflow_save(r, fd, &u, 0);
        else if (!strcmp(r->method, "PUT")) {
            if (!db_scalar(0, "SELECT COUNT(*) FROM workflows WHERE id=?", "i", ids[0]))
                http_err(fd, 404, "workflow not found");
            else h_workflow_save(r, fd, &u, ids[0]);
        } else h_workflow_delete(fd, ids[0]);
        return;
    }

    /* --- documents --- */
    if (IS("POST", "/api/documents/search")) { h_search(r, fd, &u); return; }
    if (IS("POST", "/api/prefill")) { h_prefill(r, fd, &u); return; }
    if (IS("GET", "/api/documents")) { h_documents_list(r, fd, &u); return; }
    if (IS("POST", "/api/documents")) { h_document_create(r, fd, &u); return; }
    if (IS("PUT", "/api/documents/#/folder")) { h_document_folder(r, fd, &u, ids[0]); return; }
    if (IS("GET", "/api/documents/#")) { h_document_get(fd, &u, ids[0]); return; }
    if (IS("PUT", "/api/documents/#")) { h_document_update(r, fd, &u, ids[0]); return; }
    if (IS("DELETE", "/api/documents/#")) { h_document_delete(fd, &u, ids[0]); return; }
    if (IS("POST", "/api/documents/#/versions")) { h_version_upload(r, fd, &u, ids[0]); return; }
    if (IS("GET", "/api/documents/#/versions/#/download")) {
        h_version_download(fd, &u, ids[0], ids[1]);
        return;
    }
    if (IS("POST", "/api/documents/#/workflows/#/start")) {
        h_workflow_start(fd, &u, ids[0], ids[1]);
        return;
    }
    if (IS("POST", "/api/instances/#/complete")) { h_step_complete(r, fd, &u, ids[0]); return; }
    if (IS("POST", "/api/instances/#/cancel")) { h_instance_cancel(fd, &u, ids[0]); return; }
    if (IS("POST", "/api/instances/#/restart")) { h_instance_restart(fd, &u, ids[0]); return; }
    if (IS("DELETE", "/api/instances/#")) { h_instance_delete(fd, &u, ids[0]); return; }

    /* --- saved filters --- */
    if (IS("GET", "/api/filters")) { h_filters_list(fd, &u); return; }
    if (IS("POST", "/api/filters")) { h_filter_create(r, fd, &u); return; }
    if (IS("PUT", "/api/filters/#")) { h_filter_update(r, fd, &u, ids[0]); return; }
    if (IS("DELETE", "/api/filters/#")) { h_filter_delete(fd, &u, ids[0]); return; }

    /* --- notifications & subscriptions --- */
    if (IS("GET", "/api/notifications")) { h_notifications(fd, &u); return; }
    if (IS("POST", "/api/notifications/read")) { h_notifications_read(fd, &u); return; }
    if (IS("POST", "/api/subscriptions")) { h_subscribe(r, fd, &u); return; }

    http_err(fd, 404, "not found");
}
