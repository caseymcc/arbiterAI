#ifndef ARBITER_LOOM_IMAGE_BRIDGE_H
#define ARBITER_LOOM_IMAGE_BRIDGE_H

#include "loom/serve/service/image/service.h"
#include "loom/serve/service/image/model.h"

/* Implemented inside the pinned image service translation unit. No generic
 * runtime context may be treated as an image service without this check. */
iree_status_t arbiter_loom_image_bind(const loom_serve_service_t *interface,
    loom_serve_image_service_t **out);

/* The serialized adapter exclusively borrows the idle service's existing
 * generator until its captured preparation and both frontiers retire. */
loom_serve_image_generator_t arbiter_loom_image_generator(
    loom_serve_image_service_t *service);
iree_status_t arbiter_loom_image_parse(loom_serve_image_service_t *service,
    iree_string_view_t body, loom_serve_image_request_t *out);

iree_status_t arbiter_loom_image_model_bind(loom_serve_image_generator_t generator,
    loom_serve_image_model_t **out);
/* Joins borrowed frontiers through their native workspace owner, then joins
 * actual consumer retirement before successful completion releases pins. */
iree_status_t arbiter_loom_image_wait(loom_serve_image_generator_t generator,
    const loom_runtime_execution_frontier_t *frontier);
iree_status_t arbiter_loom_image_drain(loom_serve_image_generator_t generator);

#endif
