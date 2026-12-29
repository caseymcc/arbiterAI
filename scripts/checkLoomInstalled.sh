#!/bin/bash
# The caller holds build/device locks when required by its worker.
set -euo pipefail
native=${1:?Usage: checkLoomInstalled.sh native-prefix new-output-directory}
output=${2:?Provide a new output directory}
if [[ -e "$output" ]]; then
    echo "Output already exists: $output" >&2
    exit 2
fi
mkdir -p "$output"
output=$(realpath "$output")
native=$(realpath "$native")
cmake --install build/linux_x64_debug --prefix "$output/original"
# Test relocation of ArbiterAI; the native dependency is independently installed.
mv "$output/original" "$output/prefix"
cmake -S tests/installedLoom -B "$output/consumer" \
    -DBUILD_TESTING=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    "-DCMAKE_PREFIX_PATH=$output/prefix;$native;$(pwd)/build/linux_x64_debug/vcpkg_installed/x64-linux"
cmake --build "$output/consumer" -j 4
"$output/consumer/installed_loom_consumer"
"$output/consumer/installed_loom_tests"
python3 - "$output/consumer/compile_commands.json" <<'PY'
import json, sys
commands = json.load(open(sys.argv[1]))
public = [row for row in commands if row["file"].endswith(
    ("/lifecycle.cpp", "/text.cpp", "/embedding.cpp", "/recognition.cpp", "/synthesis.cpp", "/image.cpp"))]
assert len(public) == 6, f"Expected six facade-only C++17 consumers, found {len(public)}"
for row in public:
    command = row["command"]
    assert "-std=c++17" in command, f"Expected C++17: {command}"
    assert "arbiter-loom-native" not in command and "/loom/src" not in command, \
        f"Native/upstream include path leaked to facade consumer: {command}"
print("All six facade consumers compile as C++17 without native/upstream include paths.")
PY
