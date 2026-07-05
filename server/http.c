#include "dms.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#define MAX_BODY (64u * 1024u * 1024u)

static const char *status_text(int s)
{
    switch (s) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    default:  return "Internal Server Error";
    }
}

static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

void http_send(int fd, int status, const char *ctype, const void *body, size_t len,
               const char *extra_headers)
{
    sbuf h;
    sb_init(&h);
    sb_printf(&h, "HTTP/1.1 %d %s\r\n", status, status_text(status));
    sb_printf(&h, "Content-Type: %s\r\n", ctype ? ctype : "application/octet-stream");
    sb_printf(&h, "Content-Length: %zu\r\n", len);
    sb_puts(&h, "Connection: close\r\nCache-Control: no-store\r\n");
    if (extra_headers) sb_puts(&h, extra_headers);
    sb_puts(&h, "\r\n");
    write_all(fd, h.data, h.len);
    if (body && len) write_all(fd, body, len);
    sb_free(&h);
}

void http_send_json(int fd, int status, sbuf *b)
{
    http_send(fd, status, "application/json", b->data, b->len, NULL);
    sb_free(b);
}

void http_json(int fd, int status, const char *fmt, ...)
{
    sbuf b;
    sb_init(&b);
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        char *tmp = malloc((size_t)n + 1);
        vsnprintf(tmp, (size_t)n + 1, fmt, ap2);
        sb_append(&b, tmp, (size_t)n);
        free(tmp);
    }
    va_end(ap2);
    http_send_json(fd, status, &b);
}

void http_err(int fd, int status, const char *msg)
{
    sbuf b;
    sb_init(&b);
    sb_puts(&b, "{\"error\":");
    sb_jstr(&b, msg);
    sb_puts(&b, "}");
    http_send_json(fd, status, &b);
}

int qparam(http_req *r, const char *key, char *out, size_t outsz)
{
    const char *q = r->query;
    size_t klen = strlen(key);
    while (*q) {
        const char *amp = strchr(q, '&');
        size_t seg = amp ? (size_t)(amp - q) : strlen(q);
        if (seg > klen && !strncmp(q, key, klen) && q[klen] == '=') {
            size_t vlen = seg - klen - 1;
            if (vlen >= outsz) vlen = outsz - 1;
            memcpy(out, q + klen + 1, vlen);
            out[vlen] = 0;
            return 1;
        }
        if (!amp) break;
        q = amp + 1;
    }
    out[0] = 0;
    return 0;
}

static int header_value(const char *headers, const char *name, char *out, size_t outsz)
{
    size_t nlen = strlen(name);
    for (const char *p = headers; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
        if (!strncasecmp(p, name, nlen) && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            while (*v == ' ' || *v == '\t') v++;
            size_t o = 0;
            while (*v && *v != '\r' && *v != '\n' && o < outsz - 1) out[o++] = *v++;
            out[o] = 0;
            return 1;
        }
    }
    out[0] = 0;
    return 0;
}

static void handle_conn(int cfd, http_handler h)
{
    sbuf in;
    sb_init(&in);
    size_t header_end = 0;
    size_t need_total = 0;
    char hdrbuf[8192];

    for (;;) {
        char buf[16384];
        ssize_t n = read(cfd, buf, sizeof buf);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        sb_append(&in, buf, (size_t)n);
        if (!header_end) {
            char *he = strstr(in.data, "\r\n\r\n");
            if (!he) {
                if (in.len > sizeof hdrbuf) break; /* header too large */
                continue;
            }
            header_end = (size_t)(he - in.data) + 4;
            size_t hlen = header_end < sizeof hdrbuf ? header_end : sizeof hdrbuf - 1;
            memcpy(hdrbuf, in.data, hlen);
            hdrbuf[hlen] = 0;
            char cl[32];
            header_value(hdrbuf, "Content-Length", cl, sizeof cl);
            size_t body_len = (size_t)atol(cl);
            if (body_len > MAX_BODY) {
                http_err(cfd, 413, "request body too large");
                sb_free(&in);
                return;
            }
            need_total = header_end + body_len;
        }
        if (header_end && in.len >= need_total) break;
    }

    if (!header_end) { sb_free(&in); return; }

    http_req r;
    memset(&r, 0, sizeof r);
    char url[2048] = "";
    sscanf(hdrbuf, "%7s %2047s", r.method, url);
    char *qm = strchr(url, '?');
    if (qm) {
        snprintf(r.query, sizeof r.query, "%s", qm + 1);
        *qm = 0;
    }
    snprintf(r.path, sizeof r.path, "%s", url);

    char auth[192];
    header_value(hdrbuf, "Authorization", auth, sizeof auth);
    if (!strncasecmp(auth, "Bearer ", 7))
        snprintf(r.token, sizeof r.token, "%s", auth + 7);

    r.body = in.data + header_end;
    r.body_len = in.len - header_end;

    h(&r, cfd);
    sb_free(&in);
}

int http_serve(int port, http_handler h)
{
    signal(SIGPIPE, SIG_IGN);
    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) { perror("socket"); return -1; }
    int one = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);
    if (bind(sfd, (struct sockaddr *)&addr, sizeof addr) < 0) { perror("bind"); return -1; }
    if (listen(sfd, 64) < 0) { perror("listen"); return -1; }
    printf("DMS listening on http://localhost:%d\n", port);
    for (;;) {
        int cfd = accept(sfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            continue;
        }
        handle_conn(cfd, h);
        close(cfd);
    }
    return 0;
}
