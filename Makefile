CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -O2 -D_GNU_SOURCE
LDLIBS  = -lsqlite3
SRC     = server/main.c server/util.c server/json.c server/db.c \
          server/workflow.c server/http.c server/search.c server/openapi.c \
          server/api.c server/auth.c server/users.c server/groups.c \
          server/classes.c server/workflow_api.c server/documents.c \
          server/notifications.c server/folders.c server/search_api.c \
          server/filters.c server/prefill.c
OBJ     = $(SRC:.c=.o)
BIN     = dms

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

%.o: %.c server/dms.h server/api_internal.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) $(BIN)

run: $(BIN)
	./$(BIN)

.PHONY: all clean run
