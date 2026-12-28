#ifndef ARBITER_LOOM_IMAGE_BRIDGE_H
#define ARBITER_LOOM_IMAGE_BRIDGE_H

#include "loom/serve/service/image/service.h"

/* Implemented inside the pinned image service translation unit. No generic
 * runtime context may be treated as an image service without this check. */
iree_status_t arbiter_loom_image_bind(const loom_serve_service_t *interface,
    loom_serve_image_service_t **out);

#endif
