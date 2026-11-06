#!/usr/bin/env bash
# Архивация каталога с ограничением числа резервных копий.
# Использование: ./script_02_03.sh CONFIG -a gzip|bzip2|xz|none

set -euo pipefail

usage() {
    printf '%s\n' \
        "Использование: $0 CONFIG -a АЛГОРИТМ" \
        '' \
        'АЛГОРИТМ: gzip, bzip2, xz или none (без сжатия).' \
        '' \
        'Формат CONFIG:' \
        '  src_dir=/путь/к/исходному_каталогу' \
        '  dst_dir=/путь/к/каталогу_архивов' \
        '  max_backups=5' \
        '  policy=oldest|newest' >&2
}

die() {
    printf 'Ошибка: %s\n' "$1" >&2
    exit "${2:-1}"
}

trim() {
    local value=$1
    value="${value#"${value%%[![:space:]]*}"}"
    value="${value%"${value##*[![:space:]]}"}"
    printf '%s' "$value"
}

[[ $# -eq 3 && $2 == -a ]] || { usage; exit 2; }

config_file=$1
algorithm=${3,,}

case "$algorithm" in
    gzip) compression_option=-z; extension=tar.gz ;;
    bzip2) compression_option=-j; extension=tar.bz2 ;;
    xz) compression_option=-J; extension=tar.xz ;;
    none|tar) compression_option=''; extension=tar ;;
    *) die "неподдерживаемый алгоритм '$3' (ожидается gzip, bzip2, xz или none)" 2 ;;
esac

[[ -f $config_file && -r $config_file ]] || die "не удалось прочитать конфиг: $config_file" 2

src_dir=''
dst_dir=''
max_backups=''
policy=''
declare -A seen=()
line_number=0

while IFS= read -r line || [[ -n $line ]]; do
    line_number=$((line_number + 1))
    line=${line%$'\r'}
    stripped=$(trim "$line")
    [[ -z $stripped || ${stripped:0:1} == '#' ]] && continue

    [[ $line =~ ^[[:space:]]*([a-z_]+)[[:space:]]*=(.*)$ ]] \
        || die "строка $line_number в конфиге должна иметь вид key=value" 2
    key=${BASH_REMATCH[1]}
    value=$(trim "${BASH_REMATCH[2]}")
    [[ -z ${seen[$key]+x} ]] || die "параметр '$key' указан повторно (строка $line_number)" 2
    seen[$key]=1

    case "$key" in
        src_dir) src_dir=$value ;;
        dst_dir) dst_dir=$value ;;
        max_backups) max_backups=$value ;;
        policy) policy=${value,,} ;;
        *) die "неизвестный параметр '$key' в строке $line_number" 2 ;;
    esac
done < "$config_file"

[[ -n $src_dir && -n $dst_dir && -n $max_backups && -n $policy ]] \
    || die 'в конфиге нужны src_dir, dst_dir, max_backups и policy' 2
[[ -d $src_dir ]] || die "исходный каталог не найден: $src_dir" 2
[[ $max_backups =~ ^[1-9][0-9]*$ ]] || die 'max_backups должен быть целым числом больше нуля' 2
[[ $policy == oldest || $policy == newest ]] || die "policy должен быть oldest или newest" 2

# Создаём каталог назначения только после разбора и проверки конфига.
mkdir -p -- "$dst_dir"
[[ -d $dst_dir && -w $dst_dir ]] || die "нет доступа на запись в каталог архивов: $dst_dir" 2

src_dir=$(cd -- "$src_dir" && pwd -P)
dst_dir=$(cd -- "$dst_dir" && pwd -P)

# Иначе tar поместит создаваемый архив внутрь самого себя.
case "$dst_dir/" in
    "$src_dir/"*) die 'каталог архивов не должен находиться внутри исходного каталога' 2 ;;
esac

command -v tar >/dev/null 2>&1 || die 'команда tar не найдена' 127

timestamp=$(date -u '+%Y%m%dT%H%M%SZ')
archive_name="backup-${timestamp}-$$.${extension}"
archive_path="$dst_dir/$archive_name"
tmp_archive=$(mktemp --tmpdir="$dst_dir" ".${archive_name}.tmp.XXXXXX")
trap 'rm -f -- "$tmp_archive"' EXIT

# -C позволяет сохранить в архиве имя исходного каталога, а не абсолютный путь.
parent_dir=$(dirname -- "$src_dir")
base_dir=$(basename -- "$src_dir")
if [[ -n $compression_option ]]; then
    tar -C "$parent_dir" -c "$compression_option" -f "$tmp_archive" -- "$base_dir"
else
    tar -C "$parent_dir" -cf "$tmp_archive" -- "$base_dir"
fi
mv -- "$tmp_archive" "$archive_path"
trap - EXIT
printf 'Создан архив: %s\n' "$archive_path"

# Учитываем только архивы, созданные этим скриптом. Имена сортируются по времени.
mapfile -d '' archives < <(find "$dst_dir" -maxdepth 1 -type f -name 'backup-*.tar*' -printf '%f\0' | sort -z)
while (( ${#archives[@]} > max_backups )); do
    if [[ $policy == oldest ]]; then
        victim=${archives[0]}
        archives=("${archives[@]:1}")
    else
        last_index=$((${#archives[@]} - 1))
        victim=${archives[$last_index]}
        unset 'archives[last_index]'
    fi
    rm -f -- "$dst_dir/$victim"
    printf 'Удалён архив (%s): %s\n' "$policy" "$victim"
done
