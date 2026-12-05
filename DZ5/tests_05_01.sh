#!/bin/sh
# Автоматические тесты program_05_01.
# Запуск: sh tests_05_01.sh ./program_05_01
set -eu

BIN=${1:-./program_05_01}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

fail() {
    printf 'FAIL: %s\n' "$*" >&2
    exit 1
}

# Проверяет наличие точной подстроки в файле.
contains() {
    file=$1
    text=$2
    grep -Fq -- "$text" "$file" || {
        printf 'FAIL: not found: %s\n' "$text" >&2
        cat "$file" >&2
        exit 1
    }
}

not_contains() {
    file=$1
    text=$2
    if grep -Fq -- "$text" "$file"; then
        printf 'FAIL: unexpectedly found: %s\n' "$text" >&2
        cat "$file" >&2
        exit 1
    fi
}

# Успешный запуск не должен писать в stderr (важно для санитайзеров).
run_ok() {
    name=$1
    input=$2
    "$BIN" <"$input" >"$TMP/$name.out" 2>"$TMP/$name.err" ||
        fail "$name: program returned an error"
    if [ -s "$TMP/$name.err" ]; then
        printf 'FAIL: %s wrote to stderr:\n' "$name" >&2
        cat "$TMP/$name.err" >&2
        exit 1
    fi
}


# Запуск, при котором сообщения об ошибках ввода ожидаемы.
# Вывод и stderr объединяются, но отчёт санитайзера по-прежнему считается сбоем.
run_with_expected_errors() {
    name=$1
    input=$2
    "$BIN" <"$input" >"$TMP/$name.out" 2>&1 ||
        fail "$name: program returned an error"
    if grep -Eq 'AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|runtime error:' \
        "$TMP/$name.out"; then
        printf 'FAIL: %s: sanitizer reported an error:\n' "$name" >&2
        cat "$TMP/$name.out" >&2
        exit 1
    fi
}

printf '%s\n' '--- test 1: добавление шести записей (расширение массива) ---'
{
    i=1
    while [ "$i" -le 6 ]; do
        printf '1\nService%s\nlogin%s\npassword%s\n' "$i" "$i" "$i"
        i=$((i + 1))
    done
    printf '4\n0\n'
} >"$TMP/in1"
run_ok test1 "$TMP/in1"
contains "$TMP/test1.out" 'Record added. Stack size: 6.'
i=1
while [ "$i" -le 6 ]; do
    contains "$TMP/test1.out" "Service : Service$i"
    i=$((i + 1))
done

printf '%s\n' '--- test 2: LIFO, peek и pop ---'
{
    printf '1\nAlpha\na\npa\n'
    printf '1\nBeta\nb\npb\n'
    printf '3\n'
    printf '4\n'
    printf '2\n'
    printf '4\n'
    printf '0\n'
} >"$TMP/in2"
run_ok test2 "$TMP/in2"
contains "$TMP/test2.out" 'Top record:'
contains "$TMP/test2.out" 'Service : Beta'
contains "$TMP/test2.out" 'Removed top record:'
contains "$TMP/test2.out" 'Stack size: 2.'
# Последний вывод "Show all" должен содержать только Alpha.
awk '/Stack contents \(top -> bottom\):/ {
         section = ""
     }
     {
         section = section $0 "\n"
     }
     END {
         printf "%s", section
     }' "$TMP/test2.out" >"$TMP/test2.last_show"
contains "$TMP/test2.last_show" 'Service : Alpha'
not_contains "$TMP/test2.last_show" 'Service : Beta'

printf '%s\n' '--- test 3: поиск нескольких совпадений ---'
{
    printf '1\nGitHub\nfirst\none\n'
    printf '1\nMail\nmailbox\ntwo\n'
    printf '1\nGitHub\nsecond\nthree\n'
    printf '5\nGitHub\n'
    printf '4\n0\n'
} >"$TMP/in3"
run_ok test3 "$TMP/in3"
contains "$TMP/test3.out" 'Found records: 2.'
[ "$(grep -Fc 'Service : GitHub' "$TMP/test3.out")" -eq 4 ] ||
    fail 'test3: expected two search matches and two records in show-all'

printf '%s\n' '--- test 4: операции над пустым стеком ---'
{
    printf '2\n3\n4\n5\nAnything\n0\n'
} >"$TMP/in4"
run_ok test4 "$TMP/in4"
contains "$TMP/test4.out" 'Stack is empty. Nothing to remove.'
contains "$TMP/test4.out" 'Stack is empty. Nothing to view.'
contains "$TMP/test4.out" 'Stack is empty.'
contains "$TMP/test4.out" 'No matching records.'

printf '%s\n' '--- test 5: некорректный ввод ---'
LONG=$(printf 'x%.0s' 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 \
    21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 \
    41 42 43 44 45 46 47 48 49 50 51 52 53 54 55 56 57 58 59 60 \
    61 62 63 64 65 66 67 68 69 70)
{
    printf '9\n'
    printf 'abc\n'
    printf '\n'
    printf '1\n\n'
    printf '1\n%s\n' "$LONG"
    printf '0\n'
} >"$TMP/in5"
run_with_expected_errors test5 "$TMP/in5"
contains "$TMP/test5.out" 'Invalid menu item.'
contains "$TMP/test5.out" 'the value cannot be empty.'
contains "$TMP/test5.out" 'the value is too long'
contains "$TMP/test5.out" 'Goodbye.'

printf '%s\n' '--- test 6: EOF в меню ---'
printf '' >"$TMP/in6"
run_ok test6 "$TMP/in6"
contains "$TMP/test6.out" 'Input closed. Exiting.'

printf '%s\n' '--- test 7: EOF во время ввода записи ---'
printf '1\nOnlyService\n' >"$TMP/in7"
run_ok test7 "$TMP/in7"
contains "$TMP/test7.out" 'Input closed. Exiting.'

printf '%s\n' 'Все тесты program_05_01 пройдены.'
