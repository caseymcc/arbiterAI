# Step 11: Krea image package setup prerequisite

This historical setup blocker was resolved later on 2026-12-28: the user
provided the verified prepared package at
`/mm/task/feasibility/packages/krea-2-turbo`. The current blocker is the real
native decoded RGB reference mismatch documented in
`loom-image-evidence.md`; the earlier access diagnostic below is retained
as evidence, not the current package state.

On 2026-12-28, the pinned setup acquisition planner exited **1** for the
required `image-bounded-workspace` selection:

```json
{
  "kind": "action_required",
  "provider": "hf",
  "repository": "krea/Krea-2-Turbo",
  "reason": "gate",
  "account": null,
  "credential_source": "hf auth login",
  "retry_after": 0
}
```

The diagnostic is `krea/Krea-2-Turbo: access approval is required at
https://huggingface.co/krea/Krea-2-Turbo`. No prepared Krea installation exists
in `/mm/task/feasibility/packages/krea2`. This is a setup access prerequisite;
it does not establish a native runtime, GPU or memory failure.

Exact command, inside the supplied project container:

```sh
PYTHONPATH=/mm/task/feasibility/system-library-pin/loom/py \
  /mm/task/feasibility/fetch-venv/bin/python -m loom.model.fetch_main \
  /mm/task/feasibility/library/model/krea/Krea-2-Turbo/model.json \
  --preset=image-bounded-workspace \
  --output=/mm/task/feasibility/packages/krea2 \
  --dry-run --json --no-input
```

The native system remains pinned to
`0c6717c6e97a6c8a319599f48f15f7f888c1558f`, and the library to
`8966651c36f2895cd53ac904e32954f9213a4c55`. Inspected upstream files:

| File | SHA256 |
| --- | --- |
| `model.json` | `1a2e6df62ca8e600b8d512910df97654d5c76f17629eeeb54dea2133f9521fb2` |
| `model.json.lock` | `c0a5c4c0cfcf56e9ef0d6d8a3df027c266cbdf540578423dd47d6b14b5d3980a` |

To resume, provision publisher-approved setup access through the worker's
credential mechanism, or supply a prepared installation matching the pinned
card and acquisition lock. Do not put credentials in comments or the
repository. The required selection is `image-bounded-workspace` / `image` /
`int8-convrot` / `source`, under the Krea 2 Community License. The original
repository revision is `98e0fe118d17c9e3547fbb2e25acdbae2cadf7c7`;
the quantized repository is `Comfy-Org/Krea-2` at
`1171f4dc7e325bf3734586942e737872506c73e1`.

The selected weight/tokenizer closure includes:

| Prepared path | Bytes | SHA256 |
| --- | ---: | --- |
| `parameter/dit-int8-convrot.safetensors` | 13492686496 | `8e4eeda70dd5037ab1ba2bef6b417f9f901e26093117cf397f741fc1fdaaf3f1` |
| `parameter/text-encoder.safetensors` | 8875715136 | `8434db05292f95e0041589a7c82abeb39385be59c85b54ae11caa7b45e9f4f13` |
| `parameter/vae.safetensors` | 507591892 | `ab1b61103959913d6c7e628cf793dbb2ca4726a40a3b3ae206c52b8e75bf6f08` |
| `tokenizer.json` | 11422650 | `be75606093db2094d7cd20f3c2f385c212750648bd6ea4fb2bf507a6a4c55506` |

The complete prepared installation must also retain its selected source
program closure, license, card and lock; copying just these four assets is
insufficient. The BF16 transformer and optional LoRA adapters are unnecessary.

Source inspection confirms `loom_serve_image_service_try_accept`, owned
request/consumer transfer, PNG encoding, and explicit consumer end/discard
callbacks. Step 1 already recorded the native image ownership fixture.
However, `loom_serve_service_t` at the pinned system revision exposes no
native image admission callback. Step 11 must establish a narrow explicit
bridge to the image service; it must not assume a generic `runtime.self` is
an image-service pointer. This run made no upstream patch or adapter change.

The package contract declares eight denoising steps, 512 text positions and
default 1024x1024 geometry. Width and height must be positive multiples of 16
up to 8192; image patches must be at least 16 and divisible by 16, and patches
plus text positions must fit 65536. The preset's workspace limit is
805306368 bytes, which is not a total-memory guarantee. These are inspected
upstream contracts, not newly qualified ArbiterAI controls or capabilities.
The publisher's `test/reference.json` supplies decoded RGB hashes for
`int8-convrot` at 384x384, 1024x1024 and a long-prompt case; actual native
facade execution and measured reference checks remain required.

No provider code, tests, dependency pins or capability claims changed.
The existing Loom-disabled tests passed **5/5**:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='Loom*'
```

The lock covers the factory test's existing hardware inventory probe. An
initial direct run also passed before that probe was noticed; the recorded
final verification above ran under the GPU lock. No test was added or
changed, so no new falsification recipe applies. No build or model inference
ran, no package was downloaded and no deployment was stopped or evicted.
Step 11 remains open, as do steps 12–15. Planner diagnostics and test logs
are retained under `$MM_TASK_DIR/step11-evidence` and attached to the task.
