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
    return iree_ok_status();
}
