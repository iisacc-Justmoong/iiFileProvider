#pragma once
#include "iiFileProviderNativeExport.h"
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/// An owned result allocation. JSON is UTF-8 and carries success/diagnostics;
/// payload is optional binary data. Release exactly once with response_free.
typedef struct iifp_document_response {
    char* json;
    uint8_t* payload;
    size_t payload_size;
} iifp_document_response;
/// Executes one named operation described by UTF-8 JSON, optionally borrowing
/// binary input for the duration of the call. Returns zero when a response was
/// allocated; operation errors are represented in its JSON, not in global state.
IIFILEPROVIDER_NATIVE_EXPORT int iifp_document_execute(const char* request_json,
    const uint8_t* payload, size_t payload_size, iifp_document_response* response);
/// Creates a caller-owned inactive lease; null indicates allocation failure.
IIFILEPROVIDER_NATIVE_EXPORT void* iifp_document_lease_create(void);
/// Attempts to acquire the lease; a failed acquisition can be retried.
IIFILEPROVIDER_NATIVE_EXPORT int iifp_document_lease_execute(void* lease,
    const char* request_json, const uint8_t* bookmark, size_t bookmark_size,
    iifp_document_response* response);
/// Explicitly releases the held scope and lock and reports close failures.
IIFILEPROVIDER_NATIVE_EXPORT int iifp_document_lease_release(void* lease,
    const uint8_t* failure, size_t failure_size, int check_peer, iifp_document_response* response);
/// Releases the lock, OS grant and lease memory. The pointer must not be reused.
IIFILEPROVIDER_NATIVE_EXPORT void iifp_document_lease_destroy(void* lease);
/// Releases response-owned allocations; safe for an already cleared response.
IIFILEPROVIDER_NATIVE_EXPORT void iifp_document_response_free(iifp_document_response* response);
#ifdef __cplusplus
}
#endif
