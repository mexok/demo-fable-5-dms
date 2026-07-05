#ifndef API_INTERNAL_H
#define API_INTERNAL_H

#include "dms.h"

/* ---------------- shared types ---------------- */

typedef struct {
    long id;
    char username[64];
    int is_admin, is_editor;
} user_t;

typedef struct { long group_id, user_id; } folder_owner_t;

/* ---------------- workflow auto-start events ---------------- */

#define WF_EVENT_UPLOAD 1 /* document created / new version uploaded */
#define WF_EVENT_ATTRS  2 /* attributes stored or changed */

/* ---------------- cross-domain internal helpers ---------------- */
/* (functions defined in one domain .c file and called from another) */

/* auth.c */
int  auth_user(http_req *r, user_t *u);
void hash_password(const char *salt, const char *password, char out[65]);

/* users.c */
void append_user_json(sbuf *b, long uid);

/* groups.c */
int group_access(user_t *u, long gid);
int can_edit_group_filters(user_t *u, long gid);
int user_in_group_name(long uid, const char *gname);

/* classes.c */
int class_access(user_t *u, long class_id);
int class_exists(long id);
int validate_doc_attrs(jnode *attrs, long cid, char *err, size_t errsz);
int attr_check_value(const char *type, const char *min_s, const char *max_s,
                     const char *enum_json, const char *value, char *err, size_t errsz);

/* workflow_api.c */
void append_applicable_workflows(sbuf *b, long class_id);
void auto_start_workflows(long doc_id, long cid, user_t *u, int event);

/* documents.c */
long doc_class(long doc_id);

/* notifications.c */
void notify_subscribers(long class_id, long actor, long doc_id, const char *msg);

/* folders.c */
sqlite3_stmt *effective_class_folders(long cid);
void place_doc_in_class_folders(long doc_id, long cid);
folder_owner_t folder_owner(long fid);

/* ---------------- HTTP handlers (called from the api_route dispatcher) ---------------- */

/* auth.c */
void h_login(http_req *r, int fd);
void h_logout(http_req *r, int fd);

/* users.c */
void h_shortcuts_get(int fd, user_t *u);
void h_shortcuts_save(http_req *r, int fd, user_t *u);
void h_users_list(int fd);
void h_user_create(http_req *r, int fd);
void h_user_update(http_req *r, int fd, long uid, user_t *me);
void h_user_delete(int fd, long uid, user_t *me);

/* groups.c */
void h_groups_list(int fd);
void h_group_create(http_req *r, int fd);
void h_group_delete(int fd, long gid);

/* classes.c */
void h_classes_list(int fd, user_t *u);
void h_class_get(int fd, user_t *u, long cid);
void h_class_save(http_req *r, int fd, user_t *u, long cid);
void h_class_delete(int fd, long cid);
void h_class_violations(int fd, user_t *u, long cid);

/* workflow_api.c */
void h_workflows_list(int fd);
void h_workflow_get(int fd, long wid);
void h_workflow_save(http_req *r, int fd, user_t *u, long wid);
void h_workflow_delete(int fd, long wid);
void h_dsl_doc(int fd);
void h_workflow_start(int fd, user_t *u, long doc_id, long wf_id);
void h_step_complete(http_req *r, int fd, user_t *u, long iid);
void h_instance_cancel(int fd, user_t *u, long iid);
void h_instance_restart(int fd, user_t *u, long iid);
void h_instance_delete(int fd, user_t *u, long iid);

/* documents.c */
void h_documents_list(http_req *r, int fd, user_t *u);
void h_document_create(http_req *r, int fd, user_t *u);
void h_document_get(int fd, user_t *u, long doc_id);
void h_document_update(http_req *r, int fd, user_t *u, long doc_id);
void h_document_delete(int fd, user_t *u, long doc_id);
void h_version_upload(http_req *r, int fd, user_t *u, long doc_id);
void h_version_download(int fd, user_t *u, long doc_id, long version);

/* notifications.c */
void h_notifications(int fd, user_t *u);
void h_notifications_read(int fd, user_t *u);
void h_subscribe(http_req *r, int fd, user_t *u);

/* folders.c */
void h_group_folders(int fd, user_t *u, long gid);
void h_user_folders(int fd, user_t *u, long target_uid);
void h_folder_create(http_req *r, int fd, user_t *u, long gid);
void h_user_folder_create(http_req *r, int fd, user_t *u, long target_uid);
void h_folder_update(http_req *r, int fd, user_t *u, long fid);
void h_folder_delete(int fd, user_t *u, long fid);
void h_document_folder(http_req *r, int fd, user_t *u, long doc_id);

/* search_api.c */
void h_search(http_req *r, int fd, user_t *u);

/* filters.c */
void h_filters_list(int fd, user_t *u);
void h_filter_create(http_req *r, int fd, user_t *u);
void h_filter_update(http_req *r, int fd, user_t *u, long fid);
void h_filter_delete(int fd, user_t *u, long fid);

/* prefill.c */
void h_prefill(http_req *r, int fd, user_t *u);

#endif
