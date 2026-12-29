#include "imageBridge.h"

iree_status_t arbiter_loom_image_model_bind(loom_serve_image_generator_t generator,
    loom_serve_image_model_t **out)
{
    *out=NULL;
    if(!generator.self ||
        generator.prepare != loom_serve_image_generator_prepare ||
        generator.prepare_batch != loom_serve_image_generator_prepare_batch ||
        generator.advance_batch != loom_serve_image_generator_advance ||
        generator.discard_batch != loom_serve_image_generator_discard ||
        generator.try_admit != loom_serve_image_generator_admit ||
        generator.submit != loom_serve_image_generator_submit ||
        generator.complete != loom_serve_image_generator_complete ||
        generator.set_observer != loom_serve_image_generator_set_observer)
        return iree_make_status(IREE_STATUS_INVALID_ARGUMENT,
            "Native image helper requires the pinned source image model");
    *out=generator.self;
    return iree_ok_status();
}

iree_status_t arbiter_loom_image_wait(loom_serve_image_generator_t generator,
    const loom_runtime_execution_frontier_t *frontier)
{
    loom_serve_image_model_t *model=NULL;
    IREE_RETURN_IF_ERROR(arbiter_loom_image_model_bind(generator, &model));
    iree_status_t status=loom_runtime_execution_wait(model->execution, frontier->values[0]);
    return iree_status_join(status,
        loom_runtime_execution_feedback_wait(model->execution, frontier->values[1]));
}

iree_status_t arbiter_loom_image_drain(loom_serve_image_generator_t generator)
{
    loom_serve_image_model_t *model=NULL;
    IREE_RETURN_IF_ERROR(arbiter_loom_image_model_bind(generator, &model));
    return loom_runtime_execution_drain(model->execution);
}
