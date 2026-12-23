#!/bin/sh
# CMake supplies the original compiler as the first argument.
shift
exec "${ARBITER_LOOM_PARSER_CXX:?Set by the setup command}" "$@"
