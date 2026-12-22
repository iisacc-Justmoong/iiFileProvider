#pragma once
#include <stdint.h>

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

/* Create a verified metadata-only projection of a stopped schema-5 store.
   Source and destination are absolute UTF-8 paths; destination must not exist.
   The caller owns offline coordination and the returned JSON allocation. */
char *iifp_objects_project_legacy_metadata(const char *source_database,
    const char *destination_database, const char *container, const char *source_label);

/* Capture a bounded committed ObjectStore snapshot below an existing staging
   directory. The returned handle owns its temporary package independently of
   the source handle. Close snapshot readers before releasing the handle. NULL
   indicates an error from iifp_objects_last_error on the calling thread. */
void *iifp_objects_snapshot(void *handle, const char *staging_directory,
                            uint64_t maximum_bytes, uint64_t timeout_milliseconds);

/* Capture a logically rebuilt schema-4/5 snapshot. This preserves retained
   records while excluding deleted SQLite free-page contents from the returned
   database. A changed or unverifiable extension table or referenced provider
   row identity is an error, reported as NULL through the existing error API.
   It is not authenticated, transferred or merged by this call. The
   snapshot handle has the same lifetime and cleanup rules as above. */
void *iifp_objects_logical_snapshot(void *handle, const char *staging_directory,
                                    uint64_t maximum_bytes, uint64_t timeout_milliseconds);

/* The UTF-8 directory pointer is borrowed until the snapshot handle closes. */
const char *iifp_objects_snapshot_directory(void *snapshot);
uint64_t iifp_objects_snapshot_bytes(void *snapshot);
void iifp_objects_snapshot_close(void *snapshot);

#ifdef __cplusplus
}
#endif
