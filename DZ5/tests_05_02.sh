#!/bin/sh
# Автоматические тесты program_05_02.
# Запуск: sh tests_05_02.sh ./program_05_02
set -eu

BIN=${1:-./program_05_02}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

fail() {
    printf 'FAIL: %s\n' "$*" >&2
    exit 1
}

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

# Как run_ok, но сообщения об ошибках ввода в stderr ожидаемы.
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

# Оставляет в файле $2 последний блок "List contents".
last_list_block() {
    awk '/List contents \(head -> tail\):/ {
             section = ""
         }
         {
             section = section $0 "\n"
         }
         END {
             printf "%s", section
         }' "$1" >"$2"
}

printf '%s\n' '--- test 1: добавление, навигация и границы списка ---'
{
    printf '1\nA\na\npa\n'
    printf '1\nB\nb\npb\n'
    printf '1\nC\nc\npc\n'
    printf '7\n'
    printf '4\n'
    printf '4\n'
    printf '4\n'
    printf '5\n'
    printf '5\n'
    printf '5\n'
    printf '7\n0\n'
} >"$TMP/in1"
run_ok test1 "$TMP/in1"
contains "$TMP/test1.out" 'Record added. List size: 3.'
contains "$TMP/test1.out" 'Moved to previous item.'
contains "$TMP/test1.out" 'Already at the first item.'
contains "$TMP/test1.out" 'Moved to next item.'
contains "$TMP/test1.out" 'Already at the last item.'
last_list_block "$TMP/test1.out" "$TMP/test1.last_list"
contains "$TMP/test1.last_list" 'Service : A'
contains "$TMP/test1.last_list" 'Service : B'
contains "$TMP/test1.last_list" 'Service : C'
contains "$TMP/test1.last_list" '[3] (current)'

printf '%s\n' '--- test 2: удаление среднего элемента ---'
{
    printf '1\nA\na\npa\n'
    printf '1\nB\nb\npb\n'
    printf '1\nC\nc\npc\n'
    printf '4\n'
    printf '2\n'
    printf '7\n0\n'
} >"$TMP/in2a"
run_ok test2a "$TMP/in2a"
contains "$TMP/test2a.out" 'Removed current record:'
contains "$TMP/test2a.out" '  Service : B'
last_list_block "$TMP/test2a.out" "$TMP/test2a.last_list"
contains "$TMP/test2a.last_list" 'Service : A'
contains "$TMP/test2a.last_list" 'Service : C'
not_contains "$TMP/test2a.last_list" 'Service : B'

printf '%s\n' '--- test 3: удаление первого, последнего и единственного ---'
{
    printf '1\nFirst\nf\npf\n'
    printf '1\nSecond\ns\nps\n'
    printf '4\n'          # current = First
    printf '2\n'          # удалить первый, current = Second
    printf '2\n'          # удалить последний и единственный
    printf '7\n'
    printf '2\n3\n4\n5\n6\nNope\n0\n'
} >"$TMP/in3"
run_ok test3 "$TMP/in3"
contains "$TMP/test3.out" '  Service : First'
contains "$TMP/test3.out" '  Service : Second'
contains "$TMP/test3.out" 'List is now empty.'
contains "$TMP/test3.out" 'List is empty. Nothing to remove.'
contains "$TMP/test3.out" 'List is empty. Nothing to edit.'
contains "$TMP/test3.out" 'List is empty.'
contains "$TMP/test3.out" 'No matching records.'

printf '%s\n' '--- test 4: редактирование текущей записи ---'
{
    printf '1\nServiceX\noldlogin\noldpass\n'
    printf '3\n\nnewlogin\nnewpass\n'
    printf '7\n'
    printf '3\nNewService\nnewerlogin\nnewerpass\n'
    printf '7\n0\n'
} >"$TMP/in4"
run_ok test4 "$TMP/in4"
contains "$TMP/test4.out" 'Current record updated.'
contains "$TMP/test4.out" 'ServiceX'
contains "$TMP/test4.out" 'newlogin'
contains "$TMP/test4.out" 'newpass'
contains "$TMP/test4.out" 'NewService'
contains "$TMP/test4.out" 'newerlogin'
contains "$TMP/test4.out" 'newerpass'

printf '%s\n' '--- test 5: поиск нескольких совпадений ---'
{
    printf '1\nGitHub\nfirst\none\n'
    printf '1\nMail\nmailbox\ntwo\n'
    printf '1\nGitHub\nsecond\nthree\n'
    printf '6\nGitHub\n'
    printf '2\n'
    printf '7\n0\n'
} >"$TMP/in5"
run_ok test5 "$TMP/in5"
contains "$TMP/test5.out" 'Found records: 2.'
contains "$TMP/test5.out" 'Match 1'
contains "$TMP/test5.out" 'Match 2'
last_list_block "$TMP/test5.out" "$TMP/test5.last_list"
contains "$TMP/test5.last_list" 'Service : Mail'
contains "$TMP/test5.last_list" 'Service : GitHub'
not_contains "$TMP/test5.last_list" 'Login   : first'

printf '%s\n' '--- test 6: некорректный ввод ---'
LONG=$(printf 'y%.0s' 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 \
    21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 \
    41 42 43 44 45 46 47 48 49 50 51 52 53 54 55 56 57 58 59 60 \
    61 62 63 64 65 66 67 68 69 70)
{
    printf '8\n'
    printf 'abc\n'
    printf '\n'
    printf '1\n\n'
    printf '1\n%s\n' "$LONG"
    printf '0\n'
} >"$TMP/in6"
run_with_expected_errors test6 "$TMP/in6"
contains "$TMP/test6.out" 'Invalid menu item.'
contains "$TMP/test6.out" 'the value cannot be empty.'
contains "$TMP/test6.out" 'the value is too long'
contains "$TMP/test6.out" 'Goodbye.'

printf '%s\n' '--- test 7: EOF в меню и во время ввода ---'
printf '' >"$TMP/in7"
run_ok test7 "$TMP/in7"
contains "$TMP/test7.out" 'Input closed. Exiting.'
printf '1\nOnlyService\n' >"$TMP/in8"
run_ok test8 "$TMP/in8"
contains "$TMP/test8.out" 'Input closed. Exiting.'

printf '%s\n' 'Все тесты program_05_02 пройдены.'
