#pragma once
#ifdef _WIN32
#include <stddef.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif

/* Report the version of the JSON and allocation contract below. */
int iifp_directory_metadata_api_version(void);
#ifdef _WIN32
/* Return 1 only if the Windows volume can transact a two-name exchange. */
int iifp_directory_metadata_windows_exchange_available(const wchar_t *root);
#endif
/* Inspect an existing direct root without creating an index; returns -1 on error. */
int iifp_directory_metadata_host_pending(const char *root);
/* Inspect one exact ownership-record address without authenticating it; -1 is an error. */
int iifp_directory_metadata_replica_binding_present(const char *root, const char *asset);
/* Open an absolute root: mode 0 reads, 1 edits an existing index, 2 creates it. */
void *iifp_directory_metadata_open(const char *root, int mode);
/* Release a handle after its callers have finished; NULL is harmless. */
void iifp_directory_metadata_close(void *handle);
/* Execute a bounded JSON request and return owned UTF-8 JSON, or NULL on error. */
char *iifp_directory_metadata_call(void *handle, const char *request);
/* Free a response allocated by this library; NULL is harmless. */
void iifp_directory_metadata_free(char *response);
/* Borrow the current thread's last error until its next API call. */
const char *iifp_directory_metadata_last_error(void);

#ifdef __cplusplus
}
#endif
