#!/usr/bin/env bash

set -u

log() {
    printf '[PARENT] [%s] %s\n' "$(date +%H:%M:%S)" "$*"
}

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
child_script="${script_dir}/child.sh"

if [[ ! -f "$child_script" ]]; then
    log "Ошибка: дочерний скрипт не найден: $child_script"
    exit 1
fi

log "Запускаю child.sh в фоне"
bash "$child_script" &
child_pid=$!
log "Дочерний процесс запущен, PID=${child_pid}"

log "Жду 3 секунды, пока дочерний процесс работает"
sleep 3

if kill -0 "$child_pid" 2>/dev/null; then
    log "Процесс PID=${child_pid} жив. Отправляю SIGTERM"
    kill -TERM "$child_pid"
else
    log "Процесс PID=${child_pid} уже завершился"
fi

log "Ожидаю завершения дочернего процесса"
wait "$child_pid"
status=$?

log "wait вернул код ${status}"
if (( status == 0 )); then
    log "Результат: нормальное успешное завершение"
elif (( status < 128 )); then
    log "Результат: нормальное завершение с кодом ошибки ${status}"
else
    signal_number=$((status - 128))
    signal_name=$(kill -l "$signal_number" 2>/dev/null || printf 'UNKNOWN')
    log "Результат: процесс завершён сигналом ${signal_name} (${signal_number})"
fi
