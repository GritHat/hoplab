# bash completion for hoplab
# Installed by `make install`; or, by hand:  source contrib/completions/hoplab.bash

_hoplab() {
    local cur prev cword cmd i
    local -a words
    cur=${COMP_WORDS[COMP_CWORD]}
    prev=${COMP_WORDS[COMP_CWORD-1]}
    cword=$COMP_CWORD
    words=("${COMP_WORDS[@]}")
    local cmds="run windows node monitor plan check list modules help guide snapshot version"
    local opts="--headless --until --detail --speed --seed --quiet --monitor --mode --nodes --hub --baseport
                --lang --color --jobs --names --size --at --keys --ansi --check --help --version"
    local with_value="--until|--detail|--speed|--seed|--monitor|--mode|--lang|--baseport|--nodes|--color|--jobs|--size|--at|--keys"

    case $prev in
        --detail) COMPREPLY=($(compgen -W "1 2 3" -- "$cur")); return ;;
        --color)  COMPREPLY=($(compgen -W "auto always never 16 256" -- "$cur")); return ;;
        --mode)   COMPREPLY=($(compgen -W "auto kitty tmux print" -- "$cur")); return ;;
        --lang)   COMPREPLY=($(compgen -W "en it" -- "$cur")); return ;;
        --size)   COMPREPLY=($(compgen -W "80x24 100x30 120x36 160x44" -- "$cur")); return ;;
        --until|--speed|--seed|--monitor|--nodes|--baseport|--jobs|--at|--keys) return ;;
    esac
    if [[ $cur == -* ]]; then
        COMPREPLY=($(compgen -W "$opts" -- "$cur"))
        return
    fi
    # the command: the first word that is not an option or its value
    cmd=
    for ((i = 1; i < cword; i++)); do
        if [[ ${words[i]} =~ ^($with_value)$ ]]; then
            ((i++))
        elif [[ ${words[i]} != -* ]]; then
            cmd=${words[i]}
            break
        fi
    done
    if [[ -z $cmd ]]; then
        COMPREPLY=($(compgen -W "$cmds" -- "$cur"))
        return
    fi
    case $cmd in
        run|windows|node|monitor|plan|check)
            compopt -o filenames 2>/dev/null
            COMPREPLY=($(compgen -W "$(hoplab list --names 2>/dev/null)" -- "$cur")
                       $(compgen -f -X '!*.nl' -- "$cur") $(compgen -d -- "$cur")) ;;
        help|modules)
            COMPREPLY=($(compgen -W "$(hoplab modules --names 2>/dev/null)" -- "$cur")) ;;
        snapshot)
            COMPREPLY=($(compgen -W "menu catalog guide modules wizard demos open $(hoplab list --names 2>/dev/null)" \
                         -- "$cur")) ;;
    esac
}
complete -F _hoplab hoplab
