#include "adapter.h"
#include "imageBridge.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <inttypes.h>

#include "iree/base/threading/notification.h"
#include "iree/hal/driver/amd/registration/driver_module.h"
#include "loomc/target/amd/xdna/base.h"
#include "loomc/target/amd/xdna/iree_hal.h"
#include "loomc/target/amdgpu/base.h"
#include "loomc/target/amdgpu/iree_hal.h"
#include "loomc/target/spirv/base.h"
#include "loom/runtime/device/device.h"
#include "loom/runtime/driver.h"
#include "loom/serve/server/model_registration.h"
#include "loom/serve/service/text/stream.h"
#include "loom/serve/service/speech/stream.h"
#include "loom/serve/service/speech/output.h"
#include "loom/serve/service/recognition/transcription.h"
#include "loom/serve/service/recognition/stream.h"
#include "loom/serve/service/image/output.h"
#include "iree/vm/buffer.h"
#include "loom/service/finite/embedding/protocol.h"
#include "loom/service/finite/registration.h"
#include "loom/serve/media/image.h"
#include "loom/util/json.h"

struct arbiter_loom_session {
    arbiter_loom_session_options options;
    iree_notification_t notification;
    loom_runtime_host_t *host;
    loom_runtime_device_group_t *group;
    loom_runtime_pool_t *pool;
    loom_serve_model_configuration_t configuration;
    loom_serve_model_registration_options_t factory_options;
    loom_serve_registration_t registration;
    loom_service_finite_registration_t *finite_registration;
    loom_service_finite_service_t *finite_service;
    loom_serve_service_t service;
    loom_serve_image_service_t *image_service;
    loom_runtime_service_t runtime;
    loom_runtime_driver_t driver;
    bool attempted;
    bool prepared;
    bool attached;
    bool drained;
    arbiter_loom_session_memory memory;
};

static int diagnostic(iree_status_t status, char *error, size_t capacity)
{
    if(error && capacity)
    {
        error[0]='\0';
        if(!iree_status_is_ok(status))
        {
            iree_host_size_t length=0;
            if(!iree_status_format(status, capacity, error, &length))
            {
                snprintf(error, capacity, "Loom native operation failed (code %d)",
                    (int)iree_status_code(status));
            }
            error[capacity - 1]='\0';
        }
    }
    int result=ARBITER_LOOM_FAILURE;
    switch(iree_status_code(status))
    {
        case IREE_STATUS_OK: result=ARBITER_LOOM_OK; break;
        case IREE_STATUS_INVALID_ARGUMENT:
        case IREE_STATUS_NOT_FOUND: result=ARBITER_LOOM_INVALID; break;
        case IREE_STATUS_RESOURCE_EXHAUSTED: result=ARBITER_LOOM_CAPACITY; break;
        case IREE_STATUS_UNIMPLEMENTED: result=ARBITER_LOOM_UNSUPPORTED; break;
        case IREE_STATUS_CANCELLED: result=ARBITER_LOOM_CANCELLED; break;
        default: break;
    }
    iree_status_free(status);
    return result;
}

int arbiter_loom_image_inspect(const char *url, size_t size,
    uint32_t maximum_width, uint32_t maximum_height, uint64_t maximum_bytes,
    uint32_t *width, uint32_t *height, char *error, size_t capacity)
{
    if(width) *width=0;
    if(height) *height=0;
    if(!url || !size || !width || !height || !maximum_width ||
        !maximum_height || !maximum_bytes || maximum_bytes > SIZE_MAX)
        return diagnostic(iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Loom image inspection requires input and explicit bounds"), error, capacity);
    const loom_serve_media_image_limits_t limits={
        .compressed_bytes=(size_t)maximum_bytes,
        .width=maximum_width, .height=maximum_height,
        .pixels=(uint64_t)maximum_width * maximum_height,
    };
    loom_serve_media_image_info_t info={0};
    iree_status_t status=loom_serve_media_image_inspect(
        loom_serve_media_image_source_from_data_url(iree_make_string_view(url, size)),
        &limits, iree_allocator_system(), &info);
    if(iree_status_is_ok(status))
    {
        *width=info.display_width;
        *height=info.display_height;
    }
    return diagnostic(status, error, capacity);
}

static void wake(void *self)
{
    iree_notification_post(self, IREE_ALL_WAITERS);
}

static loom_runtime_wake_callback_t observer(arbiter_loom_session *session)
{
    return (loom_runtime_wake_callback_t){wake, &session->notification};
}

static void wait_turn(arbiter_loom_session *session, int32_t ticket, bool ready)
{
    if(ready)
    {
        iree_notification_cancel_wait(&session->notification);
    }
    else
    {
        /* Timed wake permits cancellation sampling without polling native tasks.
         * A timeout never authorizes release of accepted ownership. */
        iree_notification_commit_wait(&session->notification, ticket,
            IREE_DURATION_ZERO, iree_time_now() + 10000000);
    }
}

static iree_status_t check_budget(arbiter_loom_session *session)
{
    if(!session->pool)
    {
        return iree_ok_status();
    }
    const loom_runtime_pool_statistics_t stats=loom_runtime_pool_statistics(session->pool);
    session->memory.available=1;
    const uint64_t bytes=session->memory.elastic ?
        stats.retained.committed_bytes : stats.storage.bytes_committed;
    if(bytes > session->memory.managed_peak_bytes)
    {
        session->memory.managed_peak_bytes=bytes;
    }
    if(bytes > session->options.device_memory_bytes)
    {
        return iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom managed backing exceeds configured allowance (%" PRIu64 " > %" PRIu64
            " bytes); fixed backing checks may overshoot", bytes,
            session->options.device_memory_bytes);
    }
    return iree_ok_status();
}

/* The Qwen package declares inactive SPIR-V leaves beside native AMDGPU
 * leaves. Parse its complete source without changing the selected HAL device. */
static loomc_status_t gpu_environment(loomc_allocator_t allocator,
    loomc_target_environment_t **out)
{
    loomc_target_environment_t *environments[2]={0};
    loomc_status_t status=loomc_target_environment_create_amdgpu(allocator, &environments[0]);
    if(loomc_status_is_ok(status))
        status=loomc_target_environment_create_spirv(allocator, &environments[1]);
    if(loomc_status_is_ok(status))
        status=loomc_target_environment_create(2, environments, allocator, out);
    loomc_target_environment_release(environments[1]);
    loomc_target_environment_release(environments[0]);
    return status;
}

arbiter_loom_session_memory arbiter_loom_session_memory_observation(
    const arbiter_loom_session *session)
{
    return session->memory;
}

int arbiter_loom_session_allocate(const arbiter_loom_session_options *options,
    arbiter_loom_session **out, char *error, size_t capacity)
{
    if(out)
    {
        *out=NULL;
    }
    if(!out || !options || !options->device || !options->directory ||
        !options->declaration || options->workers < 1 || options->workers > 64 ||
        options->concurrency < 1 || options->concurrency > 64 ||
        !options->context_tokens || !options->device_memory_bytes)
    {
        return diagnostic(iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Loom session requires owned declaration, device and explicit bounds"),
            error, capacity);
    }
    if(strncmp(options->device, "xdna://", 7) &&
        strncmp(options->device, "amdgpu://", 9))
    {
        return diagnostic(iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Loom session device must select xdna:// or amdgpu://"), error, capacity);
    }
    arbiter_loom_session *session=calloc(1, sizeof(*session));
    if(!session)
    {
        return diagnostic(iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom session allocation failed"), error, capacity);
    }
    session->options=*options;
    session->options.device=strdup(options->device);
    session->options.directory=strdup(options->directory);
    session->options.declaration=strdup(options->declaration);
    iree_notification_initialize(&session->notification);
    *out=session;
    if(!session->options.device || !session->options.directory ||
        !session->options.declaration)
    {
        arbiter_loom_session_release(out, NULL, 0);
        return diagnostic(iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom session input copy failed"), error, capacity);
    }
    return diagnostic(iree_ok_status(), error, capacity);
}

static iree_status_t prepare(arbiter_loom_session *session,
    arbiter_loom_cancel_fn cancelled, void *user)
{
    const iree_allocator_t allocator=iree_allocator_system();
    const bool npu=!strncmp(session->options.device, "xdna://", 7);
    session->memory.elastic=!npu;
    const loomc_iree_hal_target_provider_t *provider=npu ?
        loomc_xdna_iree_hal_target_provider() : loomc_amdgpu_iree_hal_target_provider();
    const loom_runtime_compiler_options_t compiler={
        .target_environment_create=npu ? loomc_target_environment_create_xdna :
            gpu_environment,
        .target_providers=&provider, .target_provider_count=1,
    };
    IREE_RETURN_IF_ERROR(loom_serve_model_configuration_initialize(
        iree_make_cstring_view(session->options.declaration),
        iree_make_cstring_view(session->options.directory), NULL, allocator,
        &session->configuration));
    loom_serve_model_configuration_t resolved={0};
    IREE_RETURN_IF_ERROR(loom_serve_model_configuration_resolve(
        &session->configuration, allocator, &resolved));
    loom_serve_model_configuration_deinitialize(&session->configuration);
    session->configuration=resolved;
    /* A single adapter command executes at a time. Upstream queues cannot
     * hide another unbounded admission queue behind the outer owner. */
    session->configuration.pending_requests=1;
    session->configuration.variant_capacity=0;
    session->configuration.device_index=0;
    session->configuration.pool_index=0;
    if(session->configuration.kind == LOOM_SERVICE_KIND_TEXT)
    {
        session->configuration.text.rows=1;
        session->configuration.text.max_sessions=1;
        session->configuration.text.checkpoint_capacity=0;
        session->configuration.text.session_cache_capacity=0;
        session->configuration.text.prefix_cache_capacity=0;
        session->configuration.text.cache_target_bytes=0;
        session->configuration.text.draft_depth=0;
        session->configuration.text.continuation_epochs=1;
        session->configuration.text.context_capacity=iree_min(
            session->configuration.text.context_capacity, session->options.context_tokens);
        session->configuration.text.prefill_capacity=iree_min(
            session->configuration.text.prefill_capacity,
            session->configuration.text.context_capacity);
        session->configuration.text.max_tokens=iree_min(
            session->configuration.text.max_tokens,
            session->configuration.text.context_capacity);
    }
    IREE_RETURN_IF_ERROR(loom_runtime_host_create(session->options.workers,
        NULL, &compiler, allocator, &session->host));
    iree_status_t registration_status=iree_hal_amd_driver_module_register(
        iree_hal_driver_registry_default());
    /* The process registry compares the exact immutable factory pointer. */
    if(iree_status_code(registration_status) == IREE_STATUS_ALREADY_EXISTS)
    {
        iree_status_free(registration_status);
        registration_status=iree_ok_status();
    }
    IREE_RETURN_IF_ERROR(registration_status);
    iree_hal_driver_t *driver=NULL;
    IREE_RETURN_IF_ERROR(iree_hal_driver_registry_acquire_driver(
        iree_hal_driver_registry_default(), npu ? IREE_SV("xdna") :
        IREE_SV("amdgpu"), &driver));
    const loom_runtime_device_options_t device={
        .driver=driver, .uri=iree_make_cstring_view(session->options.device),
        .name=IREE_SV("device"),
    };
    iree_status_t status=loom_runtime_device_group_allocate(
        session->host, 1, &device, allocator, &session->group);
    iree_hal_driver_release(driver);
    IREE_RETURN_IF_ERROR(status);
    const loom_runtime_pool_options_t policy={
        .elastic=!npu, .weight_slab_size=2 * 1024 * 1024,
        .state_slab_size=2 * 1024 * 1024,
        .memory_limit=npu ? 0 : session->options.device_memory_bytes,
    };
    const loom_runtime_pool_binding_t binding={.name=IREE_SV("pool"), .device_mask=1};
    IREE_RETURN_IF_ERROR(loom_runtime_device_group_create_pool(
        session->group, binding, &policy, &session->pool));
    loom_runtime_device_group_set_observer(session->group, observer(session));
    if(session->configuration.kind == LOOM_SERVICE_KIND_EMBEDDING)
    {
        const loom_service_finite_model_options_t model={
            .sources=session->configuration.sources,
            .asset_directory=session->configuration.assets,
            .options=session->configuration.options,
        };
        const loom_service_finite_registration_options_t options={
            .protocol=loom_service_embedding_protocol(),
            .name=session->configuration.name, .capacity=1,
        };
        IREE_RETURN_IF_ERROR(loom_service_finite_registration_allocate(
            loom_runtime_device_group_at(session->group, 0), session->pool,
            &model, &options, observer(session), allocator,
            &session->finite_registration));
    }
    else
    {
        session->factory_options.device_group=session->group;
        const loom_serve_registration_factory_t factory=
            loom_serve_model_registration_factory(&session->factory_options);
        if(!(factory.kinds & (1u << session->configuration.kind)))
        {
            return iree_make_status(IREE_STATUS_UNIMPLEMENTED,
                "Unsupported Loom service kind");
        }
        IREE_RETURN_IF_ERROR(factory.create(factory.self,
            &session->configuration, observer(session), NULL, allocator,
            &session->registration));
    }
    bool complete=false;
    status=iree_ok_status();
    loom_runtime_compilation_report_t report={0};
    while(!complete)
    {
        const int32_t ticket=iree_notification_prepare_wait(&session->notification);
        if(iree_status_is_ok(status) && cancelled && cancelled(user))
        {
            status=iree_make_status(IREE_STATUS_CANCELLED, "Loom preparation cancelled at owner turn");
        }
        status=iree_status_join(status, loom_runtime_device_group_advance(session->group));
        status=iree_status_join(status, check_budget(session));
        if(session->finite_registration)
        {
            status=iree_status_join(status, loom_service_finite_registration_prepare(
                session->finite_registration, iree_status_is_ok(status) ? 0 :
                LOOM_SERVICE_FINITE_LOAD_FLAG_CANCEL, &complete,
                &session->finite_service, &report));
        }
        else
        {
            status=iree_status_join(status, session->registration.prepare(
                session->registration.self, iree_status_is_ok(status) ?
                LOOM_SERVE_REGISTRATION_PREPARE_FLAG_DEMAND :
                LOOM_SERVE_REGISTRATION_PREPARE_FLAG_CANCEL,
                &complete, &session->service, &report));
        }
        wait_turn(session, ticket, complete);
    }
    status=iree_status_join(status, check_budget(session));
    if(iree_status_is_ok(status))
    {
        if(session->configuration.kind == LOOM_SERVICE_KIND_IMAGE)
        {
            IREE_RETURN_IF_ERROR(arbiter_loom_image_bind(&session->service, &session->image_service));
        }
        session->runtime=session->finite_service ?
            loom_service_finite_service_interface(session->finite_service).runtime :
            session->service.runtime;
        loom_runtime_driver_initialize(1, &session->runtime, &session->driver);
        loom_runtime_driver_set_observer(&session->driver, observer(session));
        session->attached=true;
        session->prepared=true;
    }
    return status;
}

int arbiter_loom_session_prepare(arbiter_loom_session *session,
    char *error, size_t capacity)
{
    return arbiter_loom_session_prepare_controlled(session, NULL, NULL, error, capacity);
}

int arbiter_loom_session_prepare_controlled(arbiter_loom_session *session,
    arbiter_loom_cancel_fn cancelled, void *user, char *error, size_t capacity)
{
    if(!session || session->attempted)
    {
        return diagnostic(iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Loom session preparation is single-use"), error, capacity);
    }
    session->attempted=true;
    if(cancelled && cancelled(user))
    {
        return diagnostic(iree_make_status(IREE_STATUS_CANCELLED,
            "Loom preparation cancelled before admission"), error, capacity);
    }
    return diagnostic(prepare(session, cancelled, user), error, capacity);
}

static iree_status_t text_delta(loom_serve_text_stream_span_t span,
    iree_string_builder_t *body)
{
    IREE_RETURN_IF_ERROR(iree_string_builder_append_cstring(body,
        span.kind == LOOM_SERVE_TEXT_CHAT_OUTPUT_CONTENT ?
        "{\"delta\":{\"content\":" : "{\"delta\":{\"reasoning_content\":"));
    loom_output_stream_t stream;
    loom_output_stream_for_builder(body, &stream);
    IREE_RETURN_IF_ERROR(loom_json_write_escaped_string(&stream, span.text));
    return iree_string_builder_append_cstring(body, "}}");
}

static iree_status_t text_call(arbiter_loom_session *session,
    const char *data, size_t size, arbiter_loom_output_fn output,
    arbiter_loom_cancel_fn cancelled, void *user)
{
    loom_serve_text_request_t request={0};
    iree_string_builder_initialize(iree_allocator_system(), &request.body);
    iree_status_t status=iree_string_builder_append_string(&request.body,
        iree_make_string_view(data, size));
    loom_serve_text_stream_t *call=NULL;
    if(iree_status_is_ok(status))
    {
        status=session->service.try_open_text(session->service.runtime.self, &request, &call);
    }
    /* Success moves the builder; all other outcomes preserve it. */
    iree_string_builder_deinitialize(&request.body);
    if(iree_status_is_ok(status) && !call)
    {
        status=iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom native text request capacity exhausted");
    }
    bool aborted=false;
    iree_string_builder_t body;
    iree_string_builder_initialize(iree_allocator_system(), &body);
    while(call && !loom_serve_text_stream_is_complete(call))
    {
        const int32_t ticket=iree_notification_prepare_wait(&session->notification);
        aborted |= cancelled && cancelled(user);
        session->driver.stopping |= aborted || !iree_status_is_ok(status);
        session->driver.status=iree_status_join(session->driver.status,
            loom_runtime_device_group_advance(session->group));
        session->driver.status=iree_status_join(session->driver.status, check_budget(session));
        bool progress=false;
        loom_runtime_driver_advance(&session->driver, &progress);
        loom_runtime_driver_collect(&session->driver, &progress);
        const loom_serve_text_stream_block_t *block=loom_serve_text_stream_peek(call);
        if(block)
        {
            for(iree_host_size_t i=0; i < loom_serve_text_stream_block_count(block); ++i)
            {
                if(!aborted && iree_status_is_ok(status) &&
                    iree_status_is_ok(session->driver.status))
                {
                    iree_string_builder_reset(&body);
                    status=text_delta(loom_serve_text_stream_block_at(block, i), &body);
                    if(iree_status_is_ok(status))
                    {
                        const iree_string_view_t event=iree_string_builder_view(&body);
                        output(user, event.data, event.size);
                        aborted |= cancelled && cancelled(user);
                    }
                }
            }
            loom_serve_text_stream_consume(call);
            progress=true;
        }
        wait_turn(session, ticket, progress || loom_serve_text_stream_is_complete(call));
    }
    if(call)
    {
        session->driver.status=iree_status_join(session->driver.status, check_budget(session));
        status=iree_status_join(status, loom_serve_text_stream_status(call));
        status=iree_status_join(status, iree_status_clone(session->driver.status));
        const loom_serve_text_stream_result_t *result=loom_serve_text_stream_result(call);
        if(iree_status_is_ok(status) && !aborted)
        {
            if(!result)
            {
                status=iree_make_status(IREE_STATUS_DATA_LOSS,
                    "Loom text receipt retired without a final result");
            }
            else
            {
                iree_string_builder_reset(&body);
                status=loom_serve_text_chat_response(&result->response, result->content,
                    result->reasoning, result->calls, result->finish_reason, &body);
                if(iree_status_is_ok(status))
                {
                    const iree_string_view_t event=iree_string_builder_view(&body);
                    output(user, event.data, event.size);
                    aborted |= cancelled && cancelled(user);
                }
            }
        }
        /* Completion includes accepted CPU borrower retirement. */
        loom_serve_text_stream_close(call);
    }
    iree_string_builder_deinitialize(&body);
    if(aborted)
    {
        status=iree_status_join(status, iree_make_status(IREE_STATUS_CANCELLED,
            "Loom text call cancelled; accepted work collected"));
    }
    session->driver.stopping |= aborted || !iree_status_is_ok(session->driver.status);
    return status;
}

/* Private finite PCM16LE transport. The outer owner retains data through this
 * call; the stream copies only granted F32 credit and owns revisions. */
static iree_status_t recognition_call(arbiter_loom_session *session,
    const char *data, size_t size, arbiter_loom_output_fn output,
    arbiter_loom_cancel_fn cancelled, void *user)
{
    if(size < 6 || memcmp(data, "ASR1", 4) || (size - 4) % 2 ||
        (size - 4) / 2 > 655360)
        return iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Recognition expects 1-655360 PCM16LE mono 16kHz samples");
    const size_t frames=(size - 4) / 2;
    float *samples=NULL;
    IREE_RETURN_IF_ERROR(iree_allocator_malloc(iree_allocator_system(),
        frames * sizeof(float), (void **)&samples));
    for(size_t i=0; i < frames; ++i)
    {
        const uint8_t *pcm=(const uint8_t *)data + 4 + 2 * i;
        const int32_t value=(int32_t)(pcm[0] | ((uint32_t)pcm[1] << 8));
        samples[i]=(float)(value >= 32768 ? value - 65536 : value) / 32768.0f;
    }
    const loom_serve_recognition_request_t request={
        .language=IREE_SV("en"), .temperature=0,
        .outputs=LOOM_SERVE_RECOGNITION_OUTPUT_TRANSCRIPT,
    };
    loom_serve_recognition_stream_t *call=NULL;
    iree_status_t status=session->service.try_open_recognition(
        session->service.runtime.self, &request, &call);
    if(iree_status_is_ok(status) && !call)
        status=iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom native recognition capacity exhausted");
    if(call)
    {
        const loom_serve_recognition_format_t format=loom_serve_recognition_stream_format(call);
        if(format.sample_rate != 16000 || format.channels != 1)
            status=iree_status_join(status, iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
                "Recognition native format differs from prepared 16kHz mono contract"));
    }
    bool aborted=false;
    size_t sent=0;
    while(call && !loom_serve_recognition_stream_is_complete(call))
    {
        const int32_t ticket=iree_notification_prepare_wait(&session->notification);
        aborted |= cancelled && cancelled(user);
        session->driver.stopping |= aborted || !iree_status_is_ok(status);
        bool progress=false;
        if(!session->driver.stopping && sent < frames)
        {
            iree_host_size_t accepted=0;
            status=loom_serve_recognition_stream_write(call,
                iree_make_const_byte_span(samples + sent, (frames - sent) * sizeof(float)),
                &accepted);
            sent+=accepted;
            progress=accepted != 0;
            if(sent == frames) loom_serve_recognition_stream_finish(call);
            session->driver.stopping |= !iree_status_is_ok(status);
        }
        session->driver.status=iree_status_join(session->driver.status,
            loom_runtime_device_group_advance(session->group));
        session->driver.status=iree_status_join(session->driver.status, check_budget(session));
        loom_runtime_driver_advance(&session->driver, &progress);
        loom_runtime_driver_collect(&session->driver, &progress);
        while(loom_serve_recognition_stream_peek(call))
        {
            /* The native document already owns the latest hypothesis. Consume
             * every revision to return credit; only the final document escapes. */
            loom_serve_recognition_stream_consume(call);
            progress=true;
        }
        wait_turn(session, ticket, progress || loom_serve_recognition_stream_is_complete(call));
    }
    if(call)
    {
        status=iree_status_join(status, loom_serve_recognition_stream_status(call));
        status=iree_status_join(status, iree_status_clone(session->driver.status));
        const loom_serve_recognition_document_t *document=
            loom_serve_recognition_stream_document(call);
        if(iree_status_is_ok(status) && !aborted)
        {
            /* Stable stream completion joins execution and the final event.
             * Count accepted writes directly; stable has no statistics API.
             * The finalized-document API is valid only after native success. */
            if(!document || sent != frames)
                status=iree_make_status(IREE_STATUS_DATA_LOSS,
                    "Recognition retired without a finalized document and exact input clock");
            else
            {
                iree_string_builder_t body;
                iree_string_builder_initialize(iree_allocator_system(), &body);
                status=loom_serve_recognition_document_complete(document);
                if(iree_status_is_ok(status))
                    status=loom_serve_transcription_format(document, false, &body);
                if(iree_status_is_ok(status))
                {
                    /* Append receipt facts to the upstream semantic JSON. */
                    body.size--;
                    status=iree_string_builder_append_format(&body,
                        ",\"complete\":true,\"input_frames\":%zu,\"sample_rate\":16000,\"channels\":1}", frames);
                }
                if(iree_status_is_ok(status))
                {
                    const iree_string_view_t event=iree_string_builder_view(&body);
                    output(user, event.data, event.size);
                    aborted |= cancelled && cancelled(user);
                }
                iree_string_builder_deinitialize(&body);
            }
        }
        /* Close only after callbacks and all event borrowers have retired. */
        loom_serve_recognition_stream_close(call);
    }
    iree_allocator_free(iree_allocator_system(), samples);
    if(aborted)
        status=iree_status_join(status, iree_make_status(IREE_STATUS_CANCELLED,
            "Loom recognition cancelled; accepted work collected"));
    session->driver.stopping |= aborted || !iree_status_is_ok(session->driver.status);
    return status;
}

/* Native F32 blocks are borrowed only until consume. Convert with the upstream
 * finite/saturating encoder; the outer owner copies every callback immediately. */
static iree_status_t speech_call(arbiter_loom_session *session,
    const char *data, size_t size, arbiter_loom_output_fn output,
    arbiter_loom_cancel_fn cancelled, void *user)
{
    loom_serve_speech_request_t request={0};
    iree_status_t status=loom_serve_speech_request_initialize(
        iree_make_string_view(data, size), session->configuration.name,
        iree_allocator_system(), &request);
    loom_serve_speech_stream_t *call=NULL;
    if(iree_status_is_ok(status))
        status=session->service.try_open_speech(session->service.runtime.self, &request, &call);
    loom_serve_speech_request_deinitialize(&request);
    if(iree_status_is_ok(status) && !call)
        status=iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom native speech request capacity exhausted");
    if(call)
    {
        const loom_serve_speech_format_t format=loom_serve_speech_stream_format(call);
        if(format.sample_rate != 24000 || format.channels != 1)
            status=iree_status_join(status, iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
                "Loom speech format differs from prepared 24kHz mono contract"));
    }
    bool aborted=false;
    uint64_t frames=0;
    bool finalBlock=false;
    iree_string_builder_t body;
    iree_string_builder_initialize(iree_allocator_system(), &body);
    while(call && !loom_serve_speech_stream_is_complete(call))
    {
        const int32_t ticket=iree_notification_prepare_wait(&session->notification);
        aborted |= cancelled && cancelled(user);
        session->driver.stopping |= aborted || !iree_status_is_ok(status);
        session->driver.status=iree_status_join(session->driver.status,
            loom_runtime_device_group_advance(session->group));
        session->driver.status=iree_status_join(session->driver.status, check_budget(session));
        bool progress=false;
        loom_runtime_driver_advance(&session->driver, &progress);
        loom_runtime_driver_collect(&session->driver, &progress);
        const loom_serve_speech_block_t *block=loom_serve_speech_stream_peek(call);
        if(block)
        {
            if(!aborted && iree_status_is_ok(status) && iree_status_is_ok(session->driver.status))
            {
                if(finalBlock || block->position != frames || block->frame_count > 1920 ||
                    block->samples.data_length != block->frame_count * 4 ||
                    frames + block->frame_count > 24000 * 120)
                    status=iree_make_status(IREE_STATUS_DATA_LOSS,
                        "Loom speech block clock, geometry or 120s bound violated");
                if(iree_status_is_ok(status) && block->frame_count)
                {
                    uint8_t header[12]={'P','C','M','1'};
                    for(int i=0; i < 8; ++i) header[4+i]=(uint8_t)(frames >> (8*i));
                    iree_string_builder_reset(&body);
                    status=iree_string_builder_append_string(&body,
                        iree_make_string_view((const char *)header, sizeof(header)));
                    if(iree_status_is_ok(status))
                        status=loom_serve_speech_encode_pcm16(block->samples, &body);
                    if(iree_status_is_ok(status))
                    {
                        const iree_string_view_t bytes=iree_string_builder_view(&body);
                        output(user, bytes.data, bytes.size);
                        frames+=block->frame_count;
                        aborted |= cancelled && cancelled(user);
                    }
                }
                if(iree_status_is_ok(status)) finalBlock=block->complete;
            }
            loom_serve_speech_stream_consume(call);
            progress=true;
        }
        wait_turn(session, ticket, progress || loom_serve_speech_stream_is_complete(call));
    }
    if(call)
    {
        status=iree_status_join(status, loom_serve_speech_stream_status(call));
        status=iree_status_join(status, iree_status_clone(session->driver.status));
        if(iree_status_is_ok(status) && !aborted)
        {
            /* Stable publishes source finality on the last block. Geometry
             * was checked at admission; frames sums contiguous copied blocks. */
            if(!finalBlock || !frames)
                status=iree_make_status(IREE_STATUS_DATA_LOSS,
                    "Loom speech retired without complete audio and exact frame clock");
            else
            {
                iree_string_builder_reset(&body);
                status=iree_string_builder_append_format(&body,
                    "{\"complete\":true,\"output_frames\":%" PRIu64 ",\"sample_rate\":24000,\"channels\":1}", frames);
                if(iree_status_is_ok(status))
                {
                    const iree_string_view_t bytes=iree_string_builder_view(&body);
                    output(user, bytes.data, bytes.size);
                    aborted |= cancelled && cancelled(user);
                }
            }
        }
        /* Completion joins the consumer encoder and source-release borrowers. */
        loom_serve_speech_stream_close(call);
    }
    iree_string_builder_deinitialize(&body);
    if(aborted)
        status=iree_status_join(status, iree_make_status(IREE_STATUS_CANCELLED,
            "Loom speech cancelled; accepted work collected"));
    session->driver.stopping |= aborted || !iree_status_is_ok(session->driver.status);
    return status;
}

/* Stable v0.3.0 exposes a native generator but no native image consumer.
 * Borrow only the checked idle service's generator, and retire each of its
 * two frontiers before continuation. The outer owner serializes every call. */
static iree_status_t image_checkpoint(arbiter_loom_session *session,
    arbiter_loom_cancel_fn cancelled, void *user)
{
    iree_status_t status=loom_runtime_device_group_advance(session->group);
    status=iree_status_join(status, check_budget(session));
    if(cancelled && cancelled(user))
        status=iree_status_join(status, iree_make_status(IREE_STATUS_CANCELLED,
            "Loom image cancelled at native owner checkpoint"));
    return status;
}

static iree_status_t image_call(arbiter_loom_session *session,
    const char *data, size_t size, arbiter_loom_output_fn output,
    arbiter_loom_cancel_fn cancelled, void *user)
{
    loom_serve_image_request_t request={0};
    iree_status_t status=arbiter_loom_image_parse(session->image_service,
        iree_make_string_view(data, size), &request);
    if(iree_status_is_ok(status) &&
        (request.prompt.size > 16384 || request.loras.size ||
        !((request.width == 384 && request.height == 384) ||
        (request.width == 1024 && request.height == 1024))))
        status=iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Loom native image requires <=16384 prompt bytes, no adapters and 384x384 or 1024x1024");
    const loom_serve_image_generator_t generator=
        arbiter_loom_image_generator(session->image_service);
    loom_service_prepared_request_t prepared={0};
    if(iree_status_is_ok(status))
        status=generator.prepare(generator.self, &request, &prepared);
    const uint32_t width=request.width, height=request.height;
    const iree_host_size_t length=(iree_host_size_t)width * height * 4;
    loom_service_image_prepared_t batch={0};
    if(iree_status_is_ok(status))
        status=generator.prepare_batch(generator.self, 1, &prepared, &length, &batch);
    iree_vm_buffer_release(prepared.bytes);
    loom_serve_image_request_deinitialize(&request);
    /* Both preparation functions reject without retaining caller buffers.
     * A failed batch captures no invocation, so request errors are reusable. */
    if(!iree_status_is_ok(status)) return status;

    bool resolved=false;
    while(!resolved)
    {
        const int32_t ticket=iree_notification_prepare_wait(&session->notification);
        status=iree_status_join(status, image_checkpoint(session, cancelled, user));
        iree_status_t next=generator.advance_batch(generator.self,
            !iree_status_is_ok(status), &resolved);
        const bool failed=!iree_status_is_ok(next);
        status=iree_status_join(status, next);
        wait_turn(session, ticket, resolved || failed);
        if(failed)
        {
            /* Match the stable service's preparation-error path: discard
             * unsubmitted capture. Cached producers remain model-owned and
             * model retirement joins them; no device invocation was issued. */
            generator.discard_batch(generator.self);
            return status;
        }
    }
    if(!iree_status_is_ok(status))
    {
        generator.discard_batch(generator.self);
        return status;
    }
    loom_runtime_residency_admission_t admission=LOOM_RUNTIME_RESIDENCY_ADMISSION_DEFERRED;
    while(admission == LOOM_RUNTIME_RESIDENCY_ADMISSION_DEFERRED)
    {
        const int32_t ticket=iree_notification_prepare_wait(&session->notification);
        status=iree_status_join(status, image_checkpoint(session, cancelled, user));
        if(iree_status_is_ok(status)) status=generator.try_admit(generator.self, &admission);
        wait_turn(session, ticket, !iree_status_is_ok(status) ||
            admission != LOOM_RUNTIME_RESIDENCY_ADMISSION_DEFERRED);
        if(!iree_status_is_ok(status)) break;
    }
    if(iree_status_is_ok(status) && admission != LOOM_RUNTIME_RESIDENCY_ADMISSION_ACQUIRED)
        status=iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom image parameters exceed native capacity");
    if(!iree_status_is_ok(status))
    {
        generator.discard_batch(generator.self);
        return status;
    }

    bool complete=false;
    iree_status_t execution=iree_ok_status();
    while(!complete && iree_status_is_ok(execution))
    {
        status=iree_status_join(status, image_checkpoint(session, cancelled, user));
        loom_runtime_execution_frontier_t frontier={0};
        execution=generator.submit(generator.self, iree_status_is_ok(status) ? 0 :
            LOOM_SERVE_IMAGE_SUBMIT_FLAG_CANCEL, &frontier, &complete);
        if(iree_status_is_ok(execution))
        {
            /* A submitted segment is noninterruptible. Use the upstream
             * workspace-aware waits: shared capacity and memory notifications
             * must progress along with both execution frontiers. */
            execution=arbiter_loom_image_wait(generator, &frontier);
        }
    }
    /* Frontier readiness alone is not the native invocation's full consumer
     * retirement. Match model_generate's final drain before releasing pins. */
    if(iree_status_is_ok(execution)) execution=arbiter_loom_image_drain(generator);
    status=iree_status_join(status, iree_status_clone(execution));
    if(iree_status_is_ok(execution))
    {
        const iree_const_byte_span_t rgba=generator.complete(generator.self);
        status=iree_status_join(status, image_checkpoint(session, cancelled, user));
        if(iree_status_is_ok(status) && rgba.data_length != length)
            status=iree_make_status(IREE_STATUS_DATA_LOSS, "Loom native image RGBA extent mismatch");
        iree_byte_span_t png=iree_byte_span_empty();
        if(iree_status_is_ok(status))
            status=loom_serve_image_encode_rgba8_png(width, height, rgba,
                iree_allocator_system(), &png);
        status=iree_status_join(status, image_checkpoint(session, cancelled, user));
        if(iree_status_is_ok(status) && png.data_length > 5 * 1024 * 1024)
            status=iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
                "Loom image exceeds bounded native PNG output");
        if(iree_status_is_ok(status)) output(user, (const char *)png.data, png.data_length);
        iree_allocator_free(iree_allocator_system(), png.data);
        status=iree_status_join(status, image_checkpoint(session, cancelled, user));
    }
    else
    {
        /* Failure readiness is not queue retirement. Preserve model-owned
         * payload/pins for the existing registration retirement/teardown. */
        session->driver.stopping=true;
        status=iree_status_join(iree_make_status(IREE_STATUS_INTERNAL,
            "Loom image native execution failed; model retirement required"), status);
    }
    iree_status_free(execution);
    return status;
}

int arbiter_loom_session_call(arbiter_loom_session *session,
    const char *data, size_t size, arbiter_loom_output_fn output,
    arbiter_loom_cancel_fn cancelled, void *user, char *error, size_t capacity)
{
    if(!session || !session->prepared || session->driver.stopping ||
        (!data && size) || !output)
    {
        return diagnostic(iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Loom call requires a ready session, input and output"), error, capacity);
    }
    if(!session->finite_service && !session->service.try_open_text &&
        !session->service.try_open_recognition && !session->service.try_open_speech &&
        !session->image_service)
    {
        return diagnostic(iree_make_status(IREE_STATUS_UNIMPLEMENTED,
            "This service needs its modality-specific native transport"), error, capacity);
    }
    if(cancelled && cancelled(user))
    {
        return diagnostic(iree_make_status(IREE_STATUS_CANCELLED,
            "Loom call cancelled before submission"), error, capacity);
    }
    if(session->image_service)
    {
        return diagnostic(image_call(session, data, size, output, cancelled, user), error, capacity);
    }
    if(session->service.try_open_speech)
    {
        return diagnostic(speech_call(session, data, size, output, cancelled, user), error, capacity);
    }
    if(session->service.try_open_recognition)
    {
        return diagnostic(recognition_call(session, data, size, output, cancelled, user), error, capacity);
    }
    if(session->service.try_open_text)
    {
        return diagnostic(text_call(session, data, size, output, cancelled, user), error, capacity);
    }
    iree_string_builder_t body;
    iree_string_builder_initialize(iree_allocator_system(), &body);
    iree_status_t status=iree_string_builder_append_string(&body,
        iree_make_string_view(data, size));
    loom_service_finite_call_t *call=NULL;
    if(iree_status_is_ok(status))
    {
        status=loom_service_finite_service_try_open(session->finite_service,
            &body, LOOM_SERVICE_FINITE_OUTPUT_JSON, &call);
    }
    iree_string_builder_deinitialize(&body);
    if(iree_status_is_ok(status) && !call)
    {
        status=iree_make_status(IREE_STATUS_RESOURCE_EXHAUSTED,
            "Loom native request capacity exhausted");
    }
    bool aborted=false;
    while(call && !loom_service_finite_call_is_complete(call))
    {
        const int32_t ticket=iree_notification_prepare_wait(&session->notification);
        aborted |= cancelled && cancelled(user);
        session->driver.stopping |= aborted;
        session->driver.status=iree_status_join(session->driver.status,
            loom_runtime_device_group_advance(session->group));
        session->driver.status=iree_status_join(session->driver.status, check_budget(session));
        bool progress=false;
        loom_runtime_driver_advance(&session->driver, &progress);
        loom_runtime_driver_collect(&session->driver, &progress);
        wait_turn(session, ticket, progress || loom_service_finite_call_is_complete(call));
    }
    session->driver.status=iree_status_join(session->driver.status, check_budget(session));
    if(call)
    {
        status=iree_status_join(status, loom_service_finite_call_status(call));
        if(iree_status_is_ok(status) && !aborted)
        {
            const iree_string_view_t result=loom_service_finite_call_response(call);
            output(user, result.data, result.size);
        }
        loom_service_finite_call_close(call);
    }
    status=iree_status_join(status, iree_status_clone(session->driver.status));
    if(aborted)
    {
        status=iree_status_join(status, iree_make_status(IREE_STATUS_CANCELLED,
            "Loom call cancelled; accepted work collected"));
    }
    return diagnostic(status, error, capacity);
}

int arbiter_loom_session_release(arbiter_loom_session **out,
    char *error, size_t capacity)
{
    if(!out || !*out)
    {
        return diagnostic(iree_ok_status(), error, capacity);
    }
    arbiter_loom_session *session=*out;
    session->prepared=false;
    if(session->attached && !session->drained)
    {
        session->driver.stopping=true;
        bool pending=true;
        while(pending)
        {
            const int32_t ticket=iree_notification_prepare_wait(&session->notification);
            session->driver.status=iree_status_join(session->driver.status,
                loom_runtime_device_group_advance(session->group));
            bool progress=false;
            loom_runtime_driver_advance(&session->driver, &progress);
            pending=loom_runtime_driver_collect(&session->driver, &progress);
            wait_turn(session, ticket, progress || !pending);
        }
        loom_runtime_driver_set_observer(&session->driver,
            (loom_runtime_wake_callback_t){0});
        iree_status_free(session->driver.status);
        session->driver.status=iree_ok_status();
        session->drained=true;
    }
    if(session->registration.self || session->finite_registration)
    {
        bool retired=false;
        while(!retired)
        {
            const int32_t ticket=iree_notification_prepare_wait(&session->notification);
            /* Progress all releases even after a shared terminal device error. */
            iree_status_ignore(loom_runtime_device_group_advance(session->group));
            iree_status_t status=session->finite_registration ?
                loom_service_finite_registration_retire(session->finite_registration, &retired) :
                session->registration.retire(session->registration.self, &retired);
            if(!iree_status_is_ok(status))
            {
                iree_notification_cancel_wait(&session->notification);
                return diagnostic(status, error, capacity);
            }
            wait_turn(session, ticket, retired);
        }
        if(session->finite_registration)
        {
            loom_service_finite_registration_free(session->finite_registration);
            session->finite_registration=NULL;
            session->finite_service=NULL;
        }
        else
        {
            session->registration.destroy(session->registration.self);
            memset(&session->registration, 0, sizeof(session->registration));
        }
    }
    if(session->group)
    {
        while(loom_runtime_device_group_is_pending(session->group))
        {
            const int32_t ticket=iree_notification_prepare_wait(&session->notification);
            iree_status_ignore(loom_runtime_device_group_advance(session->group));
            wait_turn(session, ticket, !loom_runtime_device_group_is_pending(session->group));
        }
        /* Detachment joins the final wake access before freeing its payload. */
        loom_runtime_device_group_set_observer(session->group,
            (loom_runtime_wake_callback_t){0});
        iree_status_t status=loom_runtime_device_group_free(session->group);
        if(!iree_status_is_ok(status))
        {
            return diagnostic(status, error, capacity);
        }
        session->group=NULL;
    }
    loom_serve_model_configuration_deinitialize(&session->configuration);
    loom_runtime_host_release(session->host);
    iree_notification_deinitialize(&session->notification);
    free((void *)session->options.device);
    free((void *)session->options.directory);
    free((void *)session->options.declaration);
    free(session);
    *out=NULL;
    return diagnostic(iree_ok_status(), error, capacity);
}
