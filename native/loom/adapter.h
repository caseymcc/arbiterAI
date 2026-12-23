#ifndef _ARBITERAI_LOOM_NATIVE_ADAPTER_H_
#define _ARBITERAI_LOOM_NATIVE_ADAPTER_H_

#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__)
#define ARBITER_LOOM_API __attribute__((visibility("default")))
#else
#define ARBITER_LOOM_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arbiter_loom_host arbiter_loom_host;

/* Private ABI. Strings have process lifetime; diagnostics are caller-owned.
 * Zero means success. No upstream types or allocations cross this boundary. */
ARBITER_LOOM_API uint32_t arbiter_loom_abi_version(void);
ARBITER_LOOM_API const char *arbiter_loom_system_revision(void);
ARBITER_LOOM_API const char *arbiter_loom_library_revision(void);
ARBITER_LOOM_API int arbiter_loom_host_create(
    uint32_t workers, arbiter_loom_host **host, char *error, size_t error_capacity);
/* Joins native workers. The caller must first retire dependent work. */
ARBITER_LOOM_API void arbiter_loom_host_release(arbiter_loom_host *host);

#ifdef __cplusplus
}
#endif
#endif
