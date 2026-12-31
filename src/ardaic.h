#pragma once

#include <stddef.h>

#include <cjson/cJSON.h>

/*
 * A client of ardaid's socket ($XDG_RUNTIME_DIR/ardai.sock): one JSON object per line.
 * Non-blocking reads for a poll() loop.
 */

struct ardaic;

/* path NULL: $XDG_RUNTIME_DIR/ardai.sock. NULL on error (err set) */
struct ardaic *ardaic_connect(const char *path, char *err, size_t errlen);
void ardaic_close(struct ardaic *a);
int ardaic_fd(const struct ardaic *a);
/* sends the object (and frees it): 0 / -1 */
int ardaic_send(struct ardaic *a, cJSON *obj);
/*
 * reads what is there and calls on() for each whole line (the object is freed after);
 * 0, or -1 when ardaid closed the connection.
 */
int ardaic_read(struct ardaic *a, void (*on)(cJSON *msg, void *ud), void *ud);
/* one request, one answer (with a timeout in ms): the answer or NULL; caller deletes */
cJSON *ardaic_call(const char *path, cJSON *req, int timeout_ms, char *err, size_t errlen);
/* the default socket path */
const char *ardaic_default_path(void);
