#!/usr/bin/env bash

set -u

log() {
    printf '[CHILD] [%s] %s\n' "$(date +%H:%M:%S)" "$*"
}

handle_term() {
    log "Получен SIGTERM (15). Завершаюсь корректно."
    exit 0
}

trap handle_term TERM

log "Запущен дочерний процесс, PID=$$"

counter=1
while true; do
    log "Работаю: тик ${counter}"
    counter=$((counter + 1))
    sleep 1
done
