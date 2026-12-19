# LFM3 budget-zero arithmetic investigation (#1111)

## Finding and boundary

The retained `LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking` regression
still fails: final text `2` for `What is 2+2? Answer with just the number.`.
The wrong answer is already the leading **unmodified model logit**, before
arbiter-ai's sampling or response splitting. A standalone program using the
same pinned llama.cpp libraries, without the arbiter-ai provider, scheduler,
slot engine or response parser, reproduces the same raw `2` then end-of-turn.
Removing both the reasoning-budget sampler and the entire sampling chain
preserves that result. A CPU-only run with all offload disabled also returns
`2`. The real GGUF template is unchanged in every comparison.

This localizes the observed failure to this model artifact's greedy completion
of its own no-thinking prompt under llama.cpp b12977. It supplies no evidence
for an arbiter-ai arithmetic, template, sampler or response-splitting repair.
It does **not** establish whether training, Q4 quantization, or an issue shared
by llama.cpp backends explains that model distribution. It does not establish
that every LFM3 artifact or every no-thinking request fails. No alternate prompt,
seed search, replacement template, newer dependency or production fix was used.

## Baseline and captured evidence

Run #33564, 2026-12-19, branch
`mm/1111-investigate-lfm3-budget-zero-arithmetic`, baseline `383c9b1`.
Reference obtained with `mm ref get lfm3-1.7b-gguf`:

```text
/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf
SHA256 3793e1e6e2266919d6e015287221b41100175a98eddaba92e111aed3b05c93c4
llama.cpp b12977, custom port version 1 (vcpkg/custom_ports/llama-cpp)
GPU: AMD Radeon Graphics (RADV GFX1151), Vulkan0, PCI 0000:f4:00.0
CPU: AMD RYZEN AI MAX+ 395 w/ Radeon 8060S
```

Commands, with one GPU lock per build or inference job:

```bash
mm ref get lfm3-1.7b-gguf
mm run --lock gpu -- ./build.sh
LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking
LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaNewArchitectureTest.*'
```

Build exit 0; single and suite exit 1. The suite passes `Lfm3Loads` and
`Lfm3LoadsAndAnswers`; only the budget-zero final-answer assertion fails
(at baseline `tests/llamaProviderTests.cpp:3065`, shifted since #1063).
Full stdout: task attachments **4147** (single), **4148** (suite).

The temporary, additive capture patch is preserved as
`diagnostics/lfm3Capture.patch`. It prints and serializes the existing test's
actual loaded template, rendered prompt, token IDs, active options and response.
It changes no request, assertion, template, sampler or production code. The
instrumented build passed; the captured test again failed the same assertion.
Full stdout: attachment **4150**. Complete capture: attachment **4149**, also
committed as `diagnostics/lfm3BudgetZeroArbiter.json`. The patch was then reversed
by restoring the byte-for-byte saved original test file.

The complete serialized prompt is:

```text
<|startoftext|><|im_start|>user
What is 2+2? Answer with just the number.<|im_end|>
<|im_start|>assistant
<think></think>
```

There is **no newline after `</think>`**; the code block's final newline is for
readability. JSON records the exact bytes. All 24 prompt token IDs:

```text
[124894,124899,5922,207,2992,355,229,26,19,26,39,41774,415,1303,278,1579,22,124900,207,124899,63514,207,124901,124902]
```

The actual loaded template's final branch is explicitly:

```jinja
{%- if add_generation_prompt -%}
    {{- "<|im_start|>assistant\n" -}}
    {%- if enable_thinking -%}
        {{- "<think>" -}}
    {%- else -%}
        {{- "<think></think>" -}}
    {%- endif -%}
{%- endif -%}
```

The capture contains its **entire** source. Both original real-template checks
pass: the generation prompt has an empty closed think block and no open block.
The final-only result is not a `4` misclassified as reasoning:

```json
{"text":"2","reasoningContent":"","finishReason":"stop","usage":{"prompt_tokens":24,"completion_tokens":1,"total_tokens":25},"fromCache":false}
```

The independent thinking test returns final text `4`, stop, 64 reasoning tokens,
66 completion tokens and 23 prompt tokens. Its complete reasoning matches the
standalone thinking control byte for byte and is retained in the baseline suite
log and standalone comparison evidence.

## Settings and controlled comparisons

Every primary comparison uses the exact same GGUF, request, 256-token cap,
temperature 0, and no explicit seed. Seed remains `LLAMA_DEFAULT_SEED`
(4294967295); there is no seed selection. Model load uses `n_gpu_layers=99`,
`load_mode=none`, default lazy mode, layer split and main GPU 0. Context:

```text
n_ctx=4096, n_batch=2048, n_ubatch=512
n_threads=32, n_threads_batch=32, n_seq_max=1, n_rs_seq=0
flash_attn=auto, type_k=f16, type_v=f16, swa_full=true
kv_offload=true, kv_unified=false
```

The GGUF supplies `top_k=50`, `repeat_penalty=1.1`, `temperature=0.1`.
The explicit request overrides temperature to 0. The effective common sampler
uses top_p=0.95, min_p=0.05, typical_p=1, repeat_last_n=64, zero frequency and
presence penalties, disabled DRY/XTC/mirostat/dynamic temperature, no user
logit bias, no grammar, and the standard sampler order. Full defaults and
GGUF values are in the capture. Context and sampler defaults are from the
same installed headers/libraries as the arbiter-ai test binary.

`diagnostics/lfm3BudgetDiagnostic.cpp` is an opt-in standalone program. It links
llama-common/llama/ggml and the existing build-info symbol archive, **not
libarbiterai**. It independently loads the model and its embedded template,
renders through upstream `common_chat_session`, tokenizes with special tokens,
uses sequence 0 and explicit positions with `llama_process`, and decodes from a
fresh context. It records raw token IDs/pieces, the five highest raw logits per
step, EOG, split response, finish reason and usage. Each invocation starts a
new process/model/context; no prompt-cache reuse occurs.

Modes deliberately isolate one layer at a time:

- `budget`: common sampler with the same GGUF defaults, template sampling
  parameters, reasoning tags/budget, and prompt-token acceptance as arbiter-ai.
- `common`: same settings, omitting only the reasoning-budget constraint.
- `greedy`: raw argmax, bypassing all samplers; this is a sampling ablation,
  not a claim to have identical sampling settings.
- Thinking control: `enable_thinking=true` through the same embedded template,
  reasoning budget unset, all other settings unchanged. This changes the
  generation suffix from `<think></think>` to `<think>` as the template specifies.
- Zero-GPU-weight-layer control: same `budget` run with only `n_gpu_layers`
  changed from 99 to 0. Logs still show Vulkan operation offload, so this
  comparison is **not** described as CPU-only.
- CPU-only control: zero GPU layers, an empty device list, `offload_kqv=false`
  and `op_offload=false`. This explicitly changes backend placement rather than
  claiming identical GPU settings.

| Run | Thinking | Sampler | GPU layers | Final text | Reasoning | Finish | Prompt / completion / total |
| --- | --- | --- | ---: | --- | --- | --- | --- |
| Arbiter-ai regression | off | common + budget 0 | 99 | `2` | empty | stop | 24 / 1 / 25 |
| Standalone matched | off | common + budget 0 | 99 | `2` | empty | stop | 24 / 1 / 25 |
| Standalone no budget sampler | off | common | 99 | `2` | empty | stop | 24 / 1 / 25 |
| Standalone raw logits | off | raw argmax | 99 | `2` | empty | stop | 24 / 1 / 25 |
| Standalone thinking control | on | common, unlimited | 99 | `4` | nonempty (64 tokens) | stop | 23 / 66 / 89 |
| Standalone zero GPU weight layers | off | common + budget 0 | 0 | `2` | empty | stop | 24 / 1 / 25 |
| Standalone CPU-only control | off | common + budget 0 | 0 | `2` | empty | stop | 24 / 1 / 25 |

The standalone matched template source, generation prompt, full prompt bytes,
**every token ID**, split response, finish reason and usage equal the arbiter-ai
capture. The closed-prompt modes all generate token **26 (`2`)**, then
**124900 (`<|im_end|>`, EOG)**. The EOG is not a visible completion token.
No reasoning token or hidden final `4` is lost in splitting.

At the first GPU decode, raw logits before any sampler are:

| Token | ID | Logit |
| --- | ---: | ---: |
| `2` | 26 | 23.897640 |
| `<think>` | 124901 | 17.354961 |
| `1` | 25 | 16.918566 |
| `4` | 28 | 15.890712 |
| `The` | 597 | 15.612943 |

The next decode's leading token is EOG (22.858757). This accounts for both
the wrong digit and normal stopping. The sampler-removal controls show that
reasoning forcing, repetition penalties, top-k filtering and response parsing
are not necessary to obtain the wrong answer. CPU-only raw logits likewise
prefer `2` (23.973045) over `4` (15.416790), then EOG (22.757542).
Its logs show CPU/CPU_REPACK model buffers and only a CPU compute buffer;
this is evidence against a Vulkan-specific explanation, not proof against an
issue shared by upstream backends.

Full per-case responses, token sequences, settings, first/last raw logits and
byte/token equality checks are committed in `diagnostics/lfm3Comparisons.json`.
Full per-step raw outputs are task attachments **4151–4155**, **4159** and
**4161**; CPU-only placement logs are **4160**. The last matched GPU run repeats
the fixed original request after adding the CPU-only diagnostic switch and
again matches the arbiter capture in every compared field. It is a source
verification repeat, not a selected alternate seed or prompt.

### Replaying the diagnostics

Use a clean tree; keep a copy of any existing test edits before applying the
capture patch. The patch is **not** part of the final test implementation.

```bash
git apply docs/diagnostics/lfm3Capture.patch
mm run --lock gpu -- ./build.sh
LFM3_DIAGNOSTIC_OUTPUT="$MM_TASK_DIR/arbiter-capture.json" \
LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking
# Expected exit 1: the retained correct-answer assertion must still fail.
git apply -R docs/diagnostics/lfm3Capture.patch
mm run --lock gpu -- ./build.sh
```

Compile the standalone program inside the project container, under a build lock:

```bash
mm run --lock gpu -- bash -c '
  base=/app/build/linux_x64_debug
  inc=$base/vcpkg_installed/x64-linux/include
  lib=$base/vcpkg_installed/x64-linux/debug/lib
  c++ -std=c++17 -g -I"$inc" -I"$inc/llama-common" \
    /app/docs/diagnostics/lfm3BudgetDiagnostic.cpp -o "$MM_TASK_DIR/lfm3-diagnostic" \
    -Wl,--start-group "$lib/libllama-common.a" "$base/libarbiterai_llama_buildinfo.a" \
    "$lib/libllama.a" "$lib/libggml.a" "$lib/libggml-cpu.a" \
    "$lib/libggml-vulkan.a" "$lib/libggml-base.a" \
    -Wl,--end-group -lvulkan -fopenmp -lpthread -ldl
'
# Each row gets its own lock; no seed/prompt selection or retry loop.
for mode in budget common greedy; do
  mm run --lock gpu -- "$MM_TASK_DIR/lfm3-diagnostic" \
    /refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf 0 "$mode" \
    "$MM_TASK_DIR/direct-$mode.json"
done
mm run --lock gpu -- "$MM_TASK_DIR/lfm3-diagnostic" \
  /refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf 1 budget \
  "$MM_TASK_DIR/direct-thinking.json"
mm run --lock gpu -- "$MM_TASK_DIR/lfm3-diagnostic" \
  /refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf 0 budget \
  "$MM_TASK_DIR/direct-zero-layers.json" 0
mm run --lock gpu -- "$MM_TASK_DIR/lfm3-diagnostic" \
  /refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf 0 budget \
  "$MM_TASK_DIR/direct-cpu-only.json" cpu
```

In this run the initial source was compiled as `$MM_TASK_DIR/raw.cpp` to
`$MM_TASK_DIR/raw`; commands used those names. After adding the explicit
CPU-only switch, the committed source was compiled to the same binary path.
The initial zero-weight-layer control wrote `direct-cpu.json`; the name does
not imply CPU-only execution. Full stdout/stderr and JSON
outputs are retained under `$MM_TASK_DIR` and attached to the task. The initially
written diagnostic had a compile error constructing `common_chat_input`; it was
corrected before any model comparison. No comparison result was discarded.

## Recommendation and scope of any follow-up

Retain the red arithmetic regression and the current budget-zero template
semantics. **Do not patch arbiter-ai's runtime based on this failure**: the
wrong raw model completion survives removal of those layers. Replacing the
GGUF template, silently enabling thinking, picking another prompt/seed or
loosening the `4` assertion would hide the demonstrated behavior.

If a product change is desired, scope it separately as model capability policy
for budget zero. First establish the artifact's supported non-thinking behavior
against its publisher/reference implementation and another quantization; those
are untested here. Then agree whether unsupported non-thinking requests should
be refused or explicitly opt into a fallback. Neither behavior is authorized by
this investigation. Any subsequent production patch must keep this exact
correct-answer regression, pin its intended budget-zero contract, and demonstrate
that the relevant checks fail when the proposed guard/fallback is narrowly
removed. Re-run the original prompt at the original settings plus the containing
LFM3 and reasoning-budget/template suites. A fallback must not silently return
reasoning when the agreed contract requires none.

## Final validation and retained regression

After restoring the original test file, `mm run --lock gpu -- ./build.sh`
exited 0 (attachment **4157**). The unchanged single regression command above
again exited 1 at only the correct-answer assertion: text `2`, empty reasoning,
stop, one completion token (attachment **4156**).

The containing `LlamaNewArchitectureTest.*` suite command above again exited 1:
`Lfm3Loads` and `Lfm3LoadsAndAnswers` passed; only
`Lfm3AnswersWithoutThinking` failed, at the same correct-answer assertion
(attachment **4158**). Its template/tag/finish/empty-reasoning checks passed.
The regression therefore **does not now pass**, and remains enabled with its
original request and `4` assertion. `git diff -- tests src` is empty and the
restored test file matches its saved pre-investigation copy with `cmp`.

No new or changed automated tests are retained, so no new test falsification
recipe is claimed. The diagnostic program is a measurement tool, not a green
replacement test; its raw `2` result is evidence of the existing failure.
#1063's assertions and production sources were restored byte for byte before
final validation. Only documentation, captured evidence and opt-in diagnostic
source are retained by #1111. The complete stdout/stderr, JSON and diagnostic
source archive is task attachment **4162** (`lfm3-budget-zero-evidence.tar.gz`);
transient originals remain under `$MM_TASK_DIR`, outside the worktree.
