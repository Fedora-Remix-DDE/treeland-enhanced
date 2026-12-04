#!/usr/bin/env sh

# Treeland selects Vulkan/GLES2/Pixman itself, based on the GPU that the
# compositor actually runs on. Do not probe or override WLR_RENDERER here;
# users can still export it manually for troubleshooting, and the compositor
# reports both the selected backend and the user override to journald.
script_path=$(realpath $(dirname "$0"))

# Use exec to replace current process instead of creating a subprocess.
# This ensures treeland directly replaces treeland.sh process, avoiding
# dual processes.
exec $script_path/treeland "$@"
