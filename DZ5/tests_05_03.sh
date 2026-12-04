#!/bin/sh
# Автоматические тесты program_05_03.
# Запуск: sh tests_05_03.sh ./program_05_03
set -eu

BIN=${1:-./program_05_03}
BASE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

fail() {
    printf 'FAIL: %s\n' "$*" >&2
    exit 1
}

check_no_sanitizer() {
    file=$1
    name=$2
    if grep -Eq 'AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|runtime error:' \
        "$file"; then
        printf 'FAIL: %s: sanitizer reported an error:\n' "$name" >&2
        cat "$file" >&2
        exit 1
    fi
}

expect_output() {
    description=$1
    expected=$2
    shift 2
    "$BIN" "$@" >"$TMP/out" 2>"$TMP/err" ||
        fail "$description: expected success"
    check_no_sanitizer "$TMP/err" "$description"
    if [ -s "$TMP/err" ]; then
        printf 'FAIL: %s: unexpected stderr:\n' "$description" >&2
        cat "$TMP/err" >&2
        exit 1
    fi
    actual=$(cat "$TMP/out")
    if [ "$actual" != "$expected" ]; then
        printf 'FAIL: %s\n  expected: %s\n  actual:   %s\n' \
            "$description" "$expected" "$actual" >&2
        exit 1
    fi
}

expect_failure() {
    description=$1
    shift
    if "$BIN" "$@" >"$TMP/out" 2>"$TMP/err"; then
        printf 'FAIL: %s: expected a non-zero exit code\n' "$description" >&2
        cat "$TMP/out" >&2
        exit 1
    fi
    check_no_sanitizer "$TMP/err" "$description"
    if [ ! -s "$TMP/err" ]; then
        printf 'FAIL: %s: expected an error message in stderr\n' "$description" >&2
        exit 1
    fi
}

printf '%s\n' '--- test 1: строка, --max и --min ---'
expect_output 'max string' '1 2 5 7 9' --max '5 2 9 1 7'
expect_output 'min string' '9 7 5 2 1' --min '5 2 9 1 7'
expect_output 'negative max' '-5 -1 0 3' --max '-5 0 -1 3'
expect_output 'negative min' '3 0 -1 -5' --min '-5 0 -1 3'

printf '%s\n' '--- test 2: ввод из файла ---'
expect_output 'file max' '-2147483648 -7 0 13 13 42 2147483647' \
    --max -f "$BASE/numbers.txt"
expect_output 'file min' '2147483647 42 13 13 0 -7 -2147483648' \
    --min -f "$BASE/numbers.txt"

printf '100\t-20\n30\n\n40 -0\n' >"$TMP/numbers_tabs.txt"
expect_output 'tabs and newlines max' '-20 0 30 40 100' \
    --max -f "$TMP/numbers_tabs.txt"
expect_output 'tabs and newlines min' '100 40 30 0 -20' \
    --min -f "$TMP/numbers_tabs.txt"

printf '' >"$TMP/empty.txt"
expect_failure 'empty file' --max -f "$TMP/empty.txt"

# Файл длиннее начального буфера чтения (4096 байт) и больше начальной
# ёмкости массива чисел.
awk 'BEGIN { for (i = 2000; i >= 1; i--) printf "%d%s", i, (i > 1 ? " " : "\n") }'     >"$TMP/large.txt"
LARGE_EXPECTED=$(awk 'BEGIN {
    for (i = 1; i <= 2000; i++) printf "%d%s", i, (i < 2000 ? " " : "")
}')
expect_output 'large file from 2000 numbers' "$LARGE_EXPECTED"     --max -f "$TMP/large.txt"

printf '%s\n' '--- test 3: границы int, повторы, один элемент ---'
expect_output 'int boundaries ascending' \
    '-2147483648 -2147483648 -1 0 1 2147483647 2147483647' \
    --max '2147483647 -2147483648 0 -1 1 -2147483648 2147483647'
expect_output 'int boundaries descending' \
    '2147483647 2147483647 1 0 -1 -2147483648 -2147483648' \
    --min '2147483647 -2147483648 0 -1 1 -2147483648 2147483647'
expect_output 'single element' '42' --max '42'
expect_output 'single negative element' '-42' --min '-42'
expect_output 'duplicates' '7 7 7 7 7' --max '7 7 7 7 7'

printf '%s\n' '--- test 4: уже отсортированные массивы ---'
expect_output 'already ascending' '1 2 3 4 5' --max '1 2 3 4 5'
expect_output 'already descending' '5 4 3 2 1' --min '5 4 3 2 1'
expect_output 'reverse to ascending' '1 2 3 4 5' --max '5 4 3 2 1'
expect_output 'reverse to descending' '5 4 3 2 1' --min '1 2 3 4 5'

printf '%s\n' '--- test 5: рост динамического массива ---'
LONG_INPUT='20 19 18 17 16 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0 -1 -2 -3 -4 -5'
LONG_EXPECTED='-5 -4 -3 -2 -1 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20'
expect_output 'more than initial capacity' "$LONG_EXPECTED" --max "$LONG_INPUT"

printf '%s\n' '--- test 6: справка ---'
"$BIN" --help >"$TMP/help.out" 2>"$TMP/help.err" || fail '--help returned an error'
check_no_sanitizer "$TMP/help.err" '--help'
grep -Fq -- '--max' "$TMP/help.out" || fail '--help: --max is not described'
grep -Fq -- '--min' "$TMP/help.out" || fail '--help: --min is not described'
grep -Fq -- '-f FILE' "$TMP/help.out" || fail '--help: -f is not described'
[ ! -s "$TMP/help.err" ] || fail '--help wrote to stderr'

printf '%s\n' '--- test 7: ошибки аргументов и данных ---'
expect_failure 'no arguments'
expect_failure 'unknown long option' --bogus
expect_failure 'unknown short option' -z
expect_failure 'both modes' --max --min '1 2'
expect_failure 'repeated mode' --max --max '1 2'
expect_failure 'no mode' '1 2'
expect_failure 'no input' --max
expect_failure 'file and string' --max -f "$BASE/numbers.txt" '1 2'
expect_failure 'string and file' --max '1 2' -f "$BASE/numbers.txt"
expect_failure 'missing file argument' --max -f
expect_failure 'nonexistent file' --max -f "$TMP/does_not_exist.txt"
expect_failure 'duplicate -f' --max -f "$BASE/numbers.txt" -f "$BASE/numbers.txt"
expect_failure 'empty string' --max ''
expect_failure 'only spaces' --max '   '
expect_failure 'invalid character' --max '1 x 2'
expect_failure 'invalid separator' --max '1,2,3'
expect_failure 'positive overflow' --max '2147483648'
expect_failure 'negative overflow' --max '-2147483649'
expect_failure 'extra input string' --max '1 2' '3 4'
expect_failure 'directory instead of file' --max -f "$TMP"

printf '%s\n' 'Все тесты program_05_03 пройдены.'
