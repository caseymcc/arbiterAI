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
typedef struct arbiter_loom_session arbiter_loom_session;
typedef int (*arbiter_loom_cancel_fn)(void *user);

enum arbiter_loom_status {
    ARBITER_LOOM_OK=0,
    ARBITER_LOOM_INVALID=1,
    ARBITER_LOOM_FAILURE=2,
    ARBITER_LOOM_CAPACITY=3,
    ARBITER_LOOM_UNSUPPORTED=4,
    ARBITER_LOOM_CANCELLED=5
};

typedef struct arbiter_loom_session_options {
    const char *device;
    const char *directory;
    const char *declaration;
    uint32_t workers;
    uint32_t concurrency;
    uint32_t context_tokens;
    uint64_t device_memory_bytes;
} arbiter_loom_session_options;

typedef struct arbiter_loom_session_memory {
    /* No pool observation exists until available is nonzero. */
    int available;
    uint64_t managed_peak_bytes;
    /* 1: elastic native physical allowance; 0: fixed backing observed at owner
     * turns, with possible allocation overshoot. Neither includes host/driver
     * overhead. This does not report total or available device memory. */
    int elastic;
} arbiter_loom_session_memory;
/* Copies observations on the serialized owner; session must be non-NULL. */
ARBITER_LOOM_API arbiter_loom_session_memory arbiter_loom_session_memory_observation(
    const arbiter_loom_session *session);

/* CPU-only upstream codec inspection; no host/device, fetch or pixel decoding.
 * Input is a complete base64 data URL. Geometry and MIME/signature agreement
 * use the same immutable codec table as native vision admission. */
ARBITER_LOOM_API int arbiter_loom_image_inspect(
    const char *url, size_t size, uint32_t maximum_width, uint32_t maximum_height,
    uint64_t maximum_bytes, uint32_t *width, uint32_t *height,
    char *error, size_t error_capacity);

/* All session methods use one serialized outer owner, never a native worker.
 * allocate copies its input and submits no work. A failed prepare still owns
 * a session and MUST be followed by release. release drains accepted work;
 * on failure it preserves *session and all remaining dependencies for retry.
 * No dependency may be freed on terminal readiness alone. */
ARBITER_LOOM_API int arbiter_loom_session_allocate(
    const arbiter_loom_session_options *options, arbiter_loom_session **session,
    char *error, size_t error_capacity);
ARBITER_LOOM_API int arbiter_loom_session_prepare(
    arbiter_loom_session *session, char *error, size_t error_capacity);
/* Cancellation is sampled between native preparation turns. Accepted compiler,
 * CPU and device work must still drain through release before freeing inputs. */
ARBITER_LOOM_API int arbiter_loom_session_prepare_controlled(
    arbiter_loom_session *session, arbiter_loom_cancel_fn cancelled, void *user,
    char *error, size_t error_capacity);
ARBITER_LOOM_API int arbiter_loom_session_release(
    arbiter_loom_session **session, char *error, size_t error_capacity);

/* Internal native transport, without HTTP framing. Input is copied by the
 * native call. Finite services publish one JSON response. Text services publish
 * ordered {"delta":{"content":...}} / {"delta":{"reasoning_content":...}}
 * records when stream=true, followed by one upstream chat-response JSON record
 * after successful execution retirement. Callback boundaries delimit records;
 * no final record is delivered on failure. Output is borrowed during callback, on the outer
 * owner. Cancellation is sampled at owner turns; accepted CPU/device work is
 * collected before return. A cancelled session stops admission until release.
 * Recognition input is ASR1 followed by 1-655360 PCM16LE mono 16kHz samples;
 * output is finalized upstream transcript JSON plus complete/input_frames/
 * sample_rate/channels receipt facts. Internal revisions are consumed in order.
 * Speech input is native speech-request JSON. Each PCM1 output record contains
 * an eight-byte little-endian playback-frame position followed by mono 24kHz
 * PCM16LE samples. Successful retirement publishes one JSON receipt containing
 * complete/output_frames/sample_rate/channels; partial audio is not a receipt.
 * Image input is bounded image-request JSON. One raw PNG is copied from the
 * native consumer; the call joins CPU/device/encoder retirement before return.
 * Terminal failures can follow that callback, so callers publish atomically
 * only after a successful call. No network transport is used. */
typedef void (*arbiter_loom_output_fn)(void *user, const char *data, size_t size);
ARBITER_LOOM_API int arbiter_loom_session_call(
    arbiter_loom_session *session, const char *data, size_t size,
    arbiter_loom_output_fn output, arbiter_loom_cancel_fn cancelled, void *user,
    char *error, size_t error_capacity);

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
