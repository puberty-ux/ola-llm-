#!/bin/bash
# Stand-in for Zig in Garlic LLM's build scripts: "zig cc ..." -> clang, "zig ld.lld ..." -> ld.lld.
# (Garlic's GPU kernels come prebuilt in chat/assets*, so only the C compiler and the linker are needed.)
cmd=$1
shift
case "$cmd" in
  cc) exec clang "$@" ;;
  ld.lld) exec ld.lld "$@" ;;
  *) echo "zig stand-in: '$cmd' is not supported" >&2; exit 1 ;;
esac
