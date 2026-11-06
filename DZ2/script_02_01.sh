#!/usr/bin/env bash
# Вывести три последних входа указанного пользователя.
# Использование: ./script_02_01.sh username out

set -euo pipefail

usage() {
    printf 'Использование: %s username out\n' "$0" >&2
}

if (( $# != 2 )); then
    usage
    exit 2
fi

username=$1
out=$2

if [[ -z $username ]]; then
    printf 'Ошибка: имя пользователя не должно быть пустым.\n' >&2
    usage
    exit 2
fi

if ! command -v last >/dev/null 2>&1; then
    printf 'Ошибка: команда last не найдена.\n' >&2
    exit 127
fi

# Оставляем только записи пользователя и не более трёх последних строк.
# Опция -F добавляет полный год и время входа.
filter_logins() {
    awk -v user="$username" '
        $1 == user && count < 3 {
            print
            count++
        }
    '
}

if [[ $out == '-' ]]; then
    last -F "$username" | filter_logins
    exit 0
fi

# Сначала формируем временный файл, чтобы не испортить старый результат
# при ошибке выполнения last или записи.
tmp=$(mktemp "${out}.tmp.XXXXXX")
trap 'rm -f -- "$tmp"' EXIT

last -F "$username" | filter_logins > "$tmp"
mv -- "$tmp" "$out"
trap - EXIT
