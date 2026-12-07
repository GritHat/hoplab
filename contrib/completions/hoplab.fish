# fish completion for hoplab
# Installed by `make install`; or copy it to ~/.config/fish/completions/

set -l cmds run windows node monitor plan check list modules help guide snapshot version
set -l with_lab run windows node monitor plan check

complete -c hoplab -f
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a run      -d 'simulate every node in this window'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a windows  -d 'one tiled window per node'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a node     -d 'run only some nodes'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a monitor  -d 'global view of a distributed run'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a plan     -d 'commands for a distributed run'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a check    -d 'verify the expect lines'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a list     -d 'scenarios in the catalog'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a modules  -d 'protocols and tools'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a help     -d 'help, or the help of a module'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a guide    -d 'study guide and curriculum'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a snapshot -d 'one frame of a screen as text'
complete -c hoplab -n "not __fish_seen_subcommand_from $cmds" -a version  -d 'print the version'

complete -c hoplab -n "__fish_seen_subcommand_from $with_lab" -a "(hoplab list --names 2>/dev/null)" -d lab
complete -c hoplab -n "__fish_seen_subcommand_from $with_lab" -F
complete -c hoplab -n "__fish_seen_subcommand_from help modules" -a "(hoplab modules --names 2>/dev/null)" -d module
complete -c hoplab -n "__fish_seen_subcommand_from snapshot" -a "menu catalog guide modules wizard demos open" -d screen
complete -c hoplab -n "__fish_seen_subcommand_from snapshot" -a "(hoplab list --names 2>/dev/null)" -d lab

complete -c hoplab -l headless -d 'no interface: print the event log'
complete -c hoplab -l until    -x -d 'headless run length'
complete -c hoplab -l detail   -x -a '1 2 3' -d 'overview, protocol messages, every frame'
complete -c hoplab -l speed    -x -d 'time scale'
complete -c hoplab -l seed     -x -d 'random seed'
complete -c hoplab -l quiet    -d 'only the result of the expectations'
complete -c hoplab -l monitor  -x -d 'report to a monitor (HOST:PORT)'
complete -c hoplab -l mode     -x -a 'auto kitty tmux print' -d 'how windows are opened'
complete -c hoplab -l nodes    -x -d 'nodes that get a window of their own'
complete -c hoplab -l hub      -d 'also be the monitor'
complete -c hoplab -l baseport -x -d 'first UDP port of the tunnels'
complete -c hoplab -l lang     -x -a 'en it' -d 'language'
complete -c hoplab -l color    -x -a 'auto always never 16 256' -d 'when to use colour'
complete -c hoplab -l jobs     -x -d 'scenarios checked in parallel'
complete -c hoplab -l names    -d 'only the names, one per line'
complete -c hoplab -l size     -x -a '80x24 100x30 120x36 160x44' -d 'snapshot: screen size'
complete -c hoplab -l at       -x -d 'snapshot: virtual time'
complete -c hoplab -l keys     -x -d 'snapshot: keys pressed first'
complete -c hoplab -l ansi     -d 'snapshot: keep the colours'
complete -c hoplab -l check    -d 'snapshot: check the panel borders'
complete -c hoplab -s h -l help    -d 'help'
complete -c hoplab -s V -l version -d 'version'
