#pragma once
#ifdef __cplusplus
extern "C" {
#endif

/* Report the version of the JSON and allocation contract below. */
int iifp_directory_metadata_api_version(void);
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
