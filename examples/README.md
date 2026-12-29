# ArbiterAI Examples

This directory contains example applications demonstrating various features of the ArbiterAI library.

## Available Examples

### CLI Chat Client (`cli/`)

A command-line interface for interactive chat sessions with LLM models.

- Interactive multi-turn chat
- Multiple providers (OpenAI, Anthropic, DeepSeek, OpenRouter, local models)
- Model selection and configuration

See [`cli/main.cpp`](cli/main.cpp) for details.

**Build target:** `arbiterAI-cli`

### HTTP Proxy Example (`proxy/`)

An example OpenAI-compatible HTTP proxy using ArbiterAI. It loads the cloud and mock
models from `examples/config/models/`. Configure API keys for cloud requests.
The standalone server is documented in the [Server Guide](../docs/server.md).

**Build target:** `arbiterAI-proxy`

### Mock Provider Example (`mock_example.cpp`)

Demonstrates the Mock provider for testing without actual LLM calls. Shows echo tag usage, streaming, conversation history, and usage statistics.

**Build target:** `arbiterAI-mock`

### Native Loom (`loom/`)

An independently built C++17 `find_package(arbiterAI)` example for local
completion, ChatClient, streaming, image-conditioned chat, NPU embeddings,
recognition, Alba speech and Krea image generation. It uses explicit prepared
packages, disabled config sync, checked terminal errors and native unload/shutdown.
Copy [`loom/models.json`](loom/models.json) into your own config directory's
`models/` subdirectory and replace the absolute package paths.

Build this example separately against an installed Loom-enabled library using
[`loom/CMakeLists.txt`](loom/CMakeLists.txt). The complete commands, device/package
prerequisites, controls and measured limits are in the
[Native Loom guide](../docs/loom.md). It is not part of the default example build
and does not fetch packages or start an inference service.

## Mock Provider Usage

The Mock provider enables testing without network calls or API keys. Use `<echo>` tags to control responses:

```cpp
#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"

// Initialize with mock configuration
arbiterAI::ArbiterAI ai;
ai.initialize({"examples/config"});

// Create chat client with mock model
arbiterAI::ChatConfig config;
config.model = "mock-model";
auto client = ai.createChatClient(config);

// Use echo tags to control response
arbiterAI::CompletionRequest request;
request.messages = {{"user", "What is 2+2? <echo>4</echo>"}};

arbiterAI::CompletionResponse response;
client->completion(request, response);
// response.text == "4"
```

### Echo Tag Quick Reference

| Pattern | Result |
|---------|--------|
| `<echo>text</echo>` | `"text"` |
| `<echo>\nline1\nline2\n</echo>` | `"line1\nline2"` |
| `<ECHO>text</ECHO>` | `"text"` (case insensitive) |
| Multiple tags | First match is used |
| No tag | Default mock message |

See the [Testing Guide](../docs/testing.md) for comprehensive documentation.

## Configuration Files

| File | Description |
|------|-------------|
| [`config/models/mock_models.json`](config/models/mock_models.json) | `mock-model` and `mock-chat` for testing without API keys |
| [`config/models/cloud_models.json`](config/models/cloud_models.json) | Sample OpenAI, Anthropic, DeepSeek and OpenRouter entries; supply credentials for the selected provider |
| [`multimodal_models.json`](multimodal_models.json) | Audio and image model config reference |
| [`stt_models.json`](stt_models.json) | Speech-to-text model config reference |

`initialize()` takes directories containing `models/*.json`, rather than individual
JSON files. To use either reference file, copy it into your own config directory's
`models/` subdirectory. `server_config.json` is a server settings example.

## Building

The CLI, proxy and mock examples are built as part of the main ArbiterAI build.
The standalone Loom example uses the separate installed-consumer commands in
the Native Loom guide.

```bash
# Inside Docker container
./build.sh
```

Build output is in `build/linux_x64_debug/`.

Run from the repository root inside the container:

```bash
# Deterministic echo and streaming with both bundled mock models, no config sync
./build/linux_x64_debug/arbiterAI-mock --offline

# HTTP proxy example on port 8080 (normal config sync remains enabled)
./build/linux_x64_debug/arbiterAI-proxy
```

The mock example's default invocation keeps normal config synchronization enabled.
`--offline` disables it for that example process; mock completions need no API keys
or network. Unit smoke coverage also disables sync and uses an isolated empty cache.

## Further Documentation

- [Testing Guide](../docs/testing.md) — Mock provider and testing strategies
- [Developer Guide](../docs/developer.md) — Architecture and API reference
- [Project Overview](../docs/project.md) — High-level project goals
