#!/usr/bin/env bash

set -u

caught() {
    local signal_name=$1
    local signal_number=$2
    printf '[%s] Caught %s (%s)\n' "$(date +%H:%M:%S)" "$signal_name" "$signal_number"
}

trap 'caught SIGTERM 15' TERM
trap 'caught SIGINT 2' INT
trap 'caught SIGHUP 1' HUP
trap 'caught SIGUSR1 10' USR1
trap 'caught SIGQUIT 3' QUIT

printf 'PID: %s\n' "$$"
printf 'Отправляйте сигналы из другого терминала, например:\n'
printf '  kill -TERM %s\n' "$$"
printf '  kill -USR1 %s\n' "$$"
printf '  kill -HUP  %s\n' "$$"
printf 'Для принудительного завершения: kill -KILL %s\n' "$$"

counter=1
while true; do
    printf '[%s] Tick %d\n' "$(date +%H:%M:%S)" "$counter"
    counter=$((counter + 1))
    sleep 2
done
