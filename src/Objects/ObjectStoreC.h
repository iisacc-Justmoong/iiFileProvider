#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Report the JSON request and ownership contract version implemented here. */
int iifp_objects_api_version(void);

/* Open a native object store: mode 0 is read-only, 1 is existing read-write,
   and 2 allows creation. Paths and identifiers are UTF-8. NULL indicates an
   error available from iifp_objects_last_error() on the calling thread. */
void *iifp_objects_open(const char *directory, const char *container, int mode);

/* Close one handle after all calls using it finish. A NULL handle is harmless. */
void iifp_objects_close(void *handle);

/* Execute a version-1 JSON request and return owned UTF-8 JSON, or NULL on
   failure. Request/response schemas are documented by the Python adapter.
   Free a successful response with iifp_objects_free on the same library. */
char *iifp_objects_call(void *handle, const char *request);

/* Release a successful result allocated by iifp_objects_call. NULL is harmless. */
void iifp_objects_free(char *result);

/* Read the last failure on this thread until the next open/call on that thread.
   The returned pointer is borrowed and must not be freed by the caller. */
const char *iifp_objects_last_error(void);

#ifdef __cplusplus
}
#endif
