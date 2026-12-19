#include <llama.h>

#include <cstdio>
#include <cstdlib>
#include <mutex>

struct Capture {
    FILE *file;
    std::mutex mutex;
};

static void captureLog(ggml_log_level, const char *text, void *user)
{
    Capture &capture=*static_cast<Capture *>(user);
    std::lock_guard<std::mutex> lock(capture.mutex);
    std::fputs(text, capture.file);
}

// Standalone fixture-capture harness, deliberately outside the offline tests.
int main(int argc, char **argv)
{
    if(argc!=5)
    {
        std::fprintf(stderr, "usage: capture MODEL LOG GPU_LAYERS MMAP\n");
        return 1;
    }
    Capture capture{std::fopen(argv[2], "w"), {}};
    if(!capture.file)
        return 2;
    llama_log_set(captureLog, &capture);
    llama_backend_init();
    llama_model_params modelParams=llama_model_default_params();
    modelParams.n_gpu_layers=std::atoi(argv[3]);
    modelParams.load_mode=std::atoi(argv[4])!=0 ? LLAMA_LOAD_MODE_MMAP : LLAMA_LOAD_MODE_AUTO;
    modelParams.progress_callback=[](float, void *) { return true; };
    llama_model *model=llama_model_load_from_file(argv[1], modelParams);
    if(!model)
        return 3;
    llama_context_params contextParams=llama_context_default_params();
    contextParams.n_ctx=4096;
    contextParams.n_batch=512;
    contextParams.n_ubatch=512;
    contextParams.n_threads=4;
    contextParams.n_threads_batch=4;
    llama_context *context=llama_init_from_model(model, contextParams);
    if(!context)
        return 4;
    llama_free(context);
    llama_model_free(model);
    llama_backend_free();
    llama_log_set(nullptr, nullptr);
    std::fclose(capture.file);
    return 0;
}
