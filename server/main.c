#include "dms.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int main(int argc, char **argv)
{
    int port = 8080;
    const char *db_path = "data/dms.db";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) db_path = argv[++i];
        else if (!strcmp(argv[i], "-w") && i + 1 < argc)
            snprintf(WEB_DIR, sizeof WEB_DIR, "%s", argv[++i]);
        else {
            fprintf(stderr, "usage: %s [-p port] [-d db_path] [-w web_dir]\n", argv[0]);
            return 1;
        }
    }
    mkdir("data", 0755);
    mkdir(FILES_DIR, 0755);
    if (db_init(db_path) != 0) return 1;
    search_reindex_missing();
    return http_serve(port, api_route) == 0 ? 0 : 1;
}
