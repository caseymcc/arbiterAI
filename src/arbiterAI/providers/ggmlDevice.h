#ifndef _ARBITERAI_PROVIDERS_GGMLDEVICE_H_
#define _ARBITERAI_PROVIDERS_GGMLDEVICE_H_

#include <ggml-backend.h>

namespace arbiterAI
{

/// Whether ggml has a GPU, which the ggml speech engines then load their models on.
inline bool hasGgmlGpu()
{
    return ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU)
        || ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_IGPU);
}

} // namespace arbiterAI

#endif//_ARBITERAI_PROVIDERS_GGMLDEVICE_H_
