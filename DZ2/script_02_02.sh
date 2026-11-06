#!/usr/bin/env bash
# Добавление пользователя через ручное изменение passwd/shadow/group.
#
# Основное использование:
#   ./script_02_02.sh -i [--dry-run]
#   ./script_02_02.sh -c CONFIG [--dry-run]
#
# -i/-t включают ручной ввод в терминале, -c/-f читают текстовый конфиг.
# В конфиге используются строки mode=..., username=..., password=....
# Старый синтаксис -n/-p/-r сохранён для совместимости.
# --dry-run только показывает строки и ничего не изменяет.

set -euo pipefail
umask 077

PASSWD_FILE=${PASSWD_FILE:-/etc/passwd}
SHADOW_FILE=${SHADOW_FILE:-/etc/shadow}
GROUP_FILE=${GROUP_FILE:-/etc/group}
LOCK_FILE=${LOCK_FILE:-/etc/.script_02_02.lock}

usage() {
    printf '%s\n' \
        "Использование:" \
        "  $0 -i [KEY [USER [PASSWORD]]] [--dry-run]" \
        "  $0 -c CONFIG [--dry-run]" \
        "" \
        "-i, -t, --interactive  ручной ввод в терминале" \
        "-c, -f, --config FILE  ввод из текстового конфигурационного файла" \
        "" \
        "Формат CONFIG (одна запись на строку):" \
        "  version=1  (необязательное поле, по умолчанию 1)" \
        "  mode=no-password|password|root" \
        "  username=USER" \
        "  password=PASSWORD  (обязателен для mode=password и mode=root)" \
        "Пустые строки и строки, начинающиеся с #, игнорируются; разделитель — =." \
        "Пароль в конфиге хранится как есть, включая символы # и =; рекомендуется chmod 600 CONFIG." \
        "" \
        "Ключ режима: 1/-n — без пароля; 2/-p — с паролем; 3/-r — UID=0." \
        "Старый синтаксис: $0 -n USER, $0 -p USER [PASSWORD], $0 -r USER [PASSWORD]." >&2
}

die() {
    printf 'Ошибка: %s\n' "$1" >&2
    exit "${2:-1}"
}

is_key() {
    case "$1" in
        -n|--no-password|-1|1|no-password|-p|--password|-2|2|password|-r|--root|--root-password|-3|3|root)
            return 0
            ;;
        *)
            return 1
            ;;
    esac
}

set_mode() {
    case "$1" in
        -n|--no-password|-1|1|no-password)
            mode=no-password
            ;;
        -p|--password|-2|2|password)
            mode=password
            ;;
        -r|--root|--root-password|-3|3|root)
            mode=root
            ;;
        *)
            return 1
            ;;
    esac
}

trim() {
    local value=$1
    value="${value#"${value%%[![:space:]]*}"}"
    value="${value%"${value##*[![:space:]]}"}"
    printf '%s' "$value"
}

read_line() {
    local prompt=$1
    printf '%s' "$prompt" >&2
    IFS= read -r REPLY || die "не удалось прочитать ввод" 2
}

read_interactive() {
    local password_again

    if (( ! mode_given )); then
        read_line 'Ключ режима [1 — без пароля, 2 — с паролем, 3 — UID=0]: '
        if ! set_mode "$REPLY"; then
            die "неизвестный ключ режима: $REPLY (ожидался 1, 2 или 3)" 2
        fi
        mode_given=1
    fi

    if (( ! username_given )); then
        read_line 'Имя пользователя: '
        username=$REPLY
        username_given=1
    fi

    if [[ $mode != no-password && $password_given -eq 0 ]]; then
        if [[ -t 0 ]]; then
            IFS= read -r -s -p 'Пароль: ' password || die "не удалось прочитать пароль" 2
            printf '\n' >&2
            IFS= read -r -s -p 'Повторите пароль: ' password_again || die "не удалось прочитать пароль" 2
            printf '\n' >&2
        else
            read_line 'Пароль: '
            password=$REPLY
            read_line 'Повторите пароль: '
            password_again=$REPLY
        fi
        password_given=1
        [[ $password == "$password_again" ]] || die "пароли не совпадают" 2
    fi
}

read_config() {
    local line line_check line_number=0 config_key config_value_raw config_source
    local config_version=1 config_mode='' config_username='' config_password=''
    local version_given=0 mode_given_in_config=0 username_given_in_config=0
    local config_password_given=0 config_permissions

    [[ -n $config_file ]] || die 'не указан путь к конфигурационному файлу' 2
    if [[ $config_file == - ]]; then
        config_source=/dev/stdin
    else
        [[ -f $config_file ]] || die "файл конфигурации не найден: $config_file" 2
        [[ -r $config_file ]] || die "нет прав чтения конфигурационного файла: $config_file" 2
        config_source=$config_file
    fi

    while IFS= read -r line || [[ -n $line ]]; do
        line_number=$((line_number + 1))
        line=${line%$'\r'}
        line_check=$(trim "$line")
        [[ -z $line_check || ${line_check:0:1} == '#' ]] && continue

        if [[ $line =~ ^[[:space:]]*([^=[:space:]]+)[[:space:]]*=(.*)$ ]]; then
            config_key=${BASH_REMATCH[1],,}
            config_value_raw=${BASH_REMATCH[2]}
        else
            die "строка $line_number в конфиге должна иметь формат key=value" 2
        fi

        case "$config_key" in
            version)
                (( ! version_given )) || die "параметр version указан несколько раз (строка $line_number)" 2
                config_version=$(trim "$config_value_raw")
                version_given=1
                ;;
            mode)
                (( ! mode_given_in_config )) || die "параметр mode указан несколько раз (строка $line_number)" 2
                config_mode=$(trim "$config_value_raw")
                mode_given_in_config=1
                ;;
            username)
                (( ! username_given_in_config )) || die "параметр username указан несколько раз (строка $line_number)" 2
                config_username=$(trim "$config_value_raw")
                username_given_in_config=1
                ;;
            password)
                (( ! config_password_given )) || die "параметр password указан несколько раз (строка $line_number)" 2
                # Не удаляем пробелы и символы #/= из значения пароля.
                config_password=$config_value_raw
                config_password_given=1
                ;;
            *)
                die "неизвестный параметр '$config_key' в строке $line_number" 2
                ;;
        esac
    done < "$config_source"

    [[ $config_version == 1 ]] || die "неподдерживаемая версия конфига: $config_version" 2
    (( mode_given_in_config )) || die 'в конфиге отсутствует параметр mode' 2
    (( username_given_in_config )) || die 'в конфиге отсутствует параметр username' 2
    if ! set_mode "$config_mode"; then
        die "неизвестный режим в конфиге: $config_mode (ожидался no-password, password или root)" 2
    fi

    mode_given=1
    username=$config_username
    username_given=1
    password=$config_password
    password_given=$config_password_given

    if [[ $mode == no-password && $password_given -eq 1 ]]; then
        die 'для режима без пароля параметр password указывать нельзя' 2
    fi
    if [[ $mode != no-password && $password_given -eq 0 ]]; then
        die 'для режима с паролем в конфиге нужен параметр password' 2
    fi

    if (( config_password_given )) && [[ $config_file != - ]]; then
        if config_permissions=$(stat -c '%a' -- "$config_file" 2>/dev/null); then
            config_permissions=${config_permissions: -3}
            if [[ ${config_permissions:1:1} != 0 || ${config_permissions:2:1} != 0 ]]; then
                printf 'Предупреждение: конфиг содержит пароль и доступен группе или другим пользователям; используйте chmod 600 -- %s\n' "$config_file" >&2
            fi
        fi
    fi
}

# Убираем необязательный флаг проверки, чтобы он не мешал разбору аргументов.
dry_run=0
arguments=()
for argument in "$@"; do
    if [[ $argument == --dry-run ]]; then
        dry_run=1
    else
        arguments+=("$argument")
    fi
done
set -- "${arguments[@]}"

input_mode=''
config_file=''
mode=''
username=''
password=''
mode_given=0
username_given=0
password_given=0

if (( $# == 0 )); then
    usage
    exit 2
fi

case "$1" in
    -i|--interactive|-t|--terminal)
        input_mode=interactive
        shift
        # Можно сразу передать старый ключ режима и имя, а пароль будет запрошен.
        if (( $# > 0 )); then
            if ! is_key "$1"; then
                usage
                exit 2
            fi
            key=$1
            set_mode "$key" || { usage; exit 2; }
            mode_given=1
            shift
            if (( $# > 0 )); then
                username=$1
                username_given=1
                shift
            fi
            if (( $# > 0 )); then
                password=$1
                password_given=1
                shift
            fi
        fi
        (( $# == 0 )) || { usage; exit 2; }
        ;;
    -c|-f|--config)
        (( $# >= 2 )) || die "после $1 нужно указать файл конфигурации" 2
        input_mode=config
        config_file=$2
        shift 2
        (( $# == 0 )) || { usage; exit 2; }
        ;;
    --config=*)
        input_mode=config
        config_file=${1#*=}
        [[ -n $config_file ]] || die 'после --config= нужно указать файл конфигурации' 2
        shift
        (( $# == 0 )) || { usage; exit 2; }
        ;;
    -h|--help)
        usage
        exit 0
        ;;
    *)
        # Принимаются оба старых варианта: KEY USER [PASSWORD] и USER KEY [PASSWORD].
        if (( $# < 2 || $# > 3 )); then
            usage
            exit 2
        fi
        if is_key "$1"; then
            key=$1
            username=$2
        else
            if ! is_key "$2"; then
                usage
                exit 2
            fi
            username=$1
            key=$2
        fi
        mode_given=1
        username_given=1
        if (( $# == 3 )); then
            password_given=1
            password=$3
        fi
        set_mode "$key" || {
            usage
            exit 2
        }
        ;;
esac

case "$input_mode" in
    interactive)
        read_interactive
        ;;
    config)
        read_config
        ;;
esac

if [[ $mode == no-password && $password_given -eq 1 ]]; then
    die "для режима без пароля пароль указывать нельзя" 2
fi

if [[ $mode != no-password && $password_given -eq 0 ]]; then
    if [[ ! -t 0 ]]; then
        die "укажите пароль третьим аргументом или запустите скрипт из терминала" 2
    fi

    IFS= read -r -s -p 'Пароль: ' password || die "не удалось прочитать пароль" 2
    printf '\n' >&2
    password_again=''
    IFS= read -r -s -p 'Повторите пароль: ' password_again || die "не удалось прочитать пароль" 2
    printf '\n' >&2
    [[ $password == "$password_again" ]] || die "пароли не совпадают" 2
fi

if [[ ! $username =~ ^[a-z_][a-z0-9_-]{0,31}$ ]]; then
    die "имя пользователя должно содержать латинские буквы, цифры, '_' или '-' и начинаться с буквы/ '_'" 2
fi

if [[ $mode != no-password && -z $password ]]; then
    die "пароль не должен быть пустым" 2
fi

if (( ! dry_run && EUID != 0 )); then
    die "для изменения $PASSWD_FILE и $SHADOW_FILE нужны права root" 1
fi

for file in "$PASSWD_FILE" "$SHADOW_FILE"; do
    [[ -f $file ]] || die "файл не найден: $file"
    [[ -r $file ]] || die "нет прав чтения: $file"
    if (( ! dry_run )); then
        [[ -w $file ]] || die "нет прав записи: $file"
    fi
done

if [[ $mode != root ]]; then
    [[ -f $GROUP_FILE ]] || die "файл не найден: $GROUP_FILE"
    [[ -r $GROUP_FILE ]] || die "нет прав чтения: $GROUP_FILE"
    if (( ! dry_run )); then
        [[ -w $GROUP_FILE ]] || die "нет прав записи: $GROUP_FILE"
    fi
fi

# Взаимоисключение не позволяет двум экземплярам одновременно менять файлы.
lock_dir=''
lock_fd_open=0
acquire_lock() {
    if command -v flock >/dev/null 2>&1; then
        exec 9>"$LOCK_FILE" || die "не удалось открыть файл блокировки: $LOCK_FILE"
        flock -x 9 || die "не удалось установить блокировку"
        lock_fd_open=1
    else
        lock_dir="${LOCK_FILE}.d"
        mkdir -- "$lock_dir" || die "скрипт уже выполняется или осталась старая блокировка: $lock_dir"
    fi
}

release_lock() {
    if [[ -n $lock_dir ]]; then
        rmdir -- "$lock_dir" 2>/dev/null || true
    fi
    if (( lock_fd_open )); then
        exec 9>&-
    fi
}

tmp_passwd=''
tmp_shadow=''
tmp_group=''
cleanup() {
    [[ -z $tmp_passwd ]] || rm -f -- "$tmp_passwd"
    [[ -z $tmp_shadow ]] || rm -f -- "$tmp_shadow"
    [[ -z $tmp_group ]] || rm -f -- "$tmp_group"
    release_lock
}
trap cleanup EXIT

if (( ! dry_run )); then
    acquire_lock
fi

name_exists() {
    local file=$1
    local result
    if ! result=$(awk -F: -v user="$username" \
        '$1 == user { print "yes"; found=1; exit } END { if (!found) print "no" }' "$file"); then
        die "не удалось прочитать файл: $file"
    fi
    [[ $result == yes ]]
}

name_exists "$PASSWD_FILE" && die "пользователь уже есть в $PASSWD_FILE: $username" 1
name_exists "$SHADOW_FILE" && die "пользователь уже есть в $SHADOW_FILE: $username" 1

uid=''
gid=''
home=''
gecos=''
if [[ $mode == root ]]; then
    uid=0
    gid=0
    home=/root
    gecos='Root-equivalent user'
else
    if name_exists "$GROUP_FILE"; then
        die "группа с таким именем уже существует: $username" 1
    fi

    uid=$(awk -F: '
        FNR == NR {
            if ($3 ~ /^[0-9]+$/) used[$3]=1
            next
        }
        {
            if ($3 ~ /^[0-9]+$/) used[$3]=1
        }
        END {
            for (id=1000; id < 60000; id++) {
                if (!(id in used)) {
                    print id
                    exit
                }
            }
        }
    ' "$PASSWD_FILE" "$GROUP_FILE")
    [[ -n $uid ]] || die 'не удалось подобрать свободный UID/GID'
    gid=$uid
    home="/home/$username"
    gecos=''
fi

shadow_password=''
if [[ $mode != no-password ]]; then
    command -v openssl >/dev/null 2>&1 || \
        die 'для хеширования пароля нужна команда openssl'
    shadow_password=$(printf '%s' "$password" | openssl passwd -6 -stdin)
    [[ $shadow_password == \$6\$* ]] || die 'не удалось создать хеш пароля'
fi

today=$(( $(date +%s) / 86400 ))
passwd_line="${username}:x:${uid}:${gid}:${gecos}:${home}:/bin/bash"
shadow_line="${username}:${shadow_password}:${today}:0:99999:7:::"
group_line="${username}:x:${gid}:"

if (( dry_run )); then
    printf 'Режим проверки: системные файлы не изменены.\n'
    printf '%s\n' "$passwd_line"
    printf '%s\n' "$shadow_line"
    [[ $mode == root ]] || printf '%s\n' "$group_line"
    exit 0
fi

backup_suffix="$(date +%Y%m%d%H%M%S).$$"
backup_file() {
    local source=$1
    local backup="${source}.script_02_02.${backup_suffix}.bak"
    cp -p -- "$source" "$backup" || die "не удалось создать резервную копию: $source"
    printf 'Резервная копия: %s\n' "$backup" >&2
}

backup_file "$PASSWD_FILE"
backup_file "$SHADOW_FILE"
[[ $mode == root ]] || backup_file "$GROUP_FILE"

tmp_passwd=$(mktemp "${PASSWD_FILE}.tmp.XXXXXX")
tmp_shadow=$(mktemp "${SHADOW_FILE}.tmp.XXXXXX")
cp -p -- "$PASSWD_FILE" "$tmp_passwd"
cp -p -- "$SHADOW_FILE" "$tmp_shadow"
printf '%s\n' "$passwd_line" >> "$tmp_passwd"
printf '%s\n' "$shadow_line" >> "$tmp_shadow"

if [[ $mode != root ]]; then
    tmp_group=$(mktemp "${GROUP_FILE}.tmp.XXXXXX")
    cp -p -- "$GROUP_FILE" "$tmp_group"
    printf '%s\n' "$group_line" >> "$tmp_group"
fi

mv -- "$tmp_passwd" "$PASSWD_FILE"
tmp_passwd=''
mv -- "$tmp_shadow" "$SHADOW_FILE"
tmp_shadow=''
if [[ $mode != root ]]; then
    mv -- "$tmp_group" "$GROUP_FILE"
    tmp_group=''
fi

printf 'Пользователь %s добавлен: UID=%s, GID=%s.\n' "$username" "$uid" "$gid"
if [[ $mode == root ]]; then
    printf 'ВНИМАНИЕ: UID=0 предоставляет полные права root.\n' >&2
elif [[ $mode == no-password ]]; then
    printf 'ВНИМАНИЕ: пустой пароль позволяет вход без пароля.\n' >&2
fi
