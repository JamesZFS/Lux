#!/usr/bin/env bash
# Execute to start a child shell, or source to update the current Bash/Zsh shell.

volume_rendering_setpath() {
    local script sourced root target remaining entry
    if [[ -n ${ZSH_VERSION:-} ]]; then
        script=${(%):-%x}
        [[ $ZSH_EVAL_CONTEXT == *:file:* ]] && sourced=yes
    else
        script=${BASH_SOURCE[0]}
        [[ $script != "$0" ]] && sourced=yes
    fi

    if [[ $# -gt 1 || ( ${1:-build} != build && $1 != build-debug ) ]]; then
        echo "Usage: ./setpath.sh [build|build-debug]" >&2
        return 2
    fi

    root=$(cd -- "$(dirname -- "$script")" && pwd -P) || return 1
    target="$root/${1:-build}"
    if [[ ! -d $target ]]; then
        echo "Build directory not found: $target" >&2
        return 1
    fi

    # Switching builds should leave only the selected directory on PATH.
    remaining=":$PATH:"
    for entry in ":$root/build:" ":$root/build-debug:"; do
        remaining=${remaining//$entry/:}
    done
    remaining=${remaining#:}
    export PATH="$target:${remaining%:}"

    if [[ ${sourced:-} != yes ]]; then
        exec "${SHELL:-/bin/bash}"
    fi
}

volume_rendering_setpath "$@"
