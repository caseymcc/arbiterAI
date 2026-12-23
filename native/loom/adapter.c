#include "adapter.h"
#include "identity.h"

#include <stdio.h>

#include "loom/runtime/host/host.h"

uint32_t arbiter_loom_abi_version(void)
{
    return ARBITER_LOOM_NATIVE_ABI;
}

const char *arbiter_loom_system_revision(void)
{
    return ARBITER_LOOM_SYSTEM_REVISION;
}

const char *arbiter_loom_library_revision(void)
{
    return ARBITER_LOOM_LIBRARY_REVISION;
}

int arbiter_loom_host_create(
    uint32_t workers, arbiter_loom_host **host, char *error, size_t error_capacity)
{
    if(error && error_capacity)
    {
        error[0]='\0';
    }
    if(!host)
    {
        if(error && error_capacity)
        {
            snprintf(error, error_capacity, "Loom host output is required");
        }
        return 1;
    }
    *host=NULL;
    if(workers < 1 || workers > 64)
    {
        if(error && error_capacity)
        {
            snprintf(error, error_capacity, "Loom worker count must be in [1, 64]");
        }
        return 1;
    }
    loom_runtime_host_t *native=NULL;
    iree_status_t status=loom_runtime_host_create(
        workers, NULL, NULL, iree_allocator_system(), &native);
    if(!iree_status_is_ok(status))
    {
        if(error && error_capacity)
        {
            iree_host_size_t length=0;
            if(!iree_status_format(status, error_capacity, error, &length))
            {
                snprintf(error, error_capacity, "Loom native host creation failed");
            }
        }
        iree_status_free(status);
        return 2;
    }
    *host=(arbiter_loom_host *)native;
    return 0;
}

void arbiter_loom_host_release(arbiter_loom_host *host)
{
    loom_runtime_host_release((loom_runtime_host_t *)host);
}
