#include "imageBridge.h"

iree_status_t arbiter_loom_image_bind(const loom_serve_service_t *interface,
    loom_serve_image_service_t **out)
{
    *out=NULL;
    if(interface->kind != LOOM_SERVICE_KIND_IMAGE || !interface->runtime.self ||
        !interface->runtime.vtable ||
        interface->runtime.vtable->advance != loom_serve_image_advance ||
        interface->runtime.vtable->is_pending != loom_serve_image_is_pending ||
        interface->snapshot != loom_serve_image_snapshot)
        return iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Native image bridge requires the pinned image implementation");
    /* This implementation creates runtime.self from this exact type in
     * loom_serve_image_service_interface above. Callback identity establishes
     * that pairing without relying on a generic service layout convention. */
    *out=interface->runtime.self;
    if((*out)->count || (*out)->phase != IMAGE_PHASE_IDLE || (*out)->stopping)
    {
        *out=NULL;
        return iree_make_status(IREE_STATUS_FAILED_PRECONDITION,
            "Native image bridge requires an idle exclusively owned service");
    }
    return iree_ok_status();
}

loom_serve_image_generator_t arbiter_loom_image_generator(
    loom_serve_image_service_t *service)
{
    return service->generator;
}

iree_status_t arbiter_loom_image_parse(loom_serve_image_service_t *service,
    iree_string_view_t body, loom_serve_image_request_t *out)
{
    return loom_serve_image_request_initialize(body, service->options.name,
        service->options.width, service->options.height, service->host_allocator, out);
}
