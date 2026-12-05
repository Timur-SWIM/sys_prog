/*
 * program_05_03.c — сортировка целых чисел пирамидальной сортировкой.
 *
 * Режимы:
 *     --max  Max Heap, результат по возрастанию;
 *     --min  Min Heap, результат по убыванию.
 *
 * Вход: строка с числами или файл, указанный после -f.
 *
 * Сборка:
 *     make -f make_05_03.mk
 *
 * Примеры:
 *     ./program_05_03 --max "5 2 9 1 7"
 *     ./program_05_03 --min -f numbers.txt
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INITIAL_ARRAY_CAPACITY 16U
#define FILE_BUFFER_CAPACITY 4096U

typedef enum {
    MODE_NONE = 0,
    MODE_MAX,
    MODE_MIN
} SortMode;

typedef struct {
    int *data;
    size_t size;
    size_t capacity;
} IntArray;

/* Инициализирует пустой динамический массив. */
static void array_init(IntArray *array)
{
    array->data = NULL;
    array->size = 0;
    array->capacity = 0;
}

/*
 * Добавляет число в конец массива, при необходимости расширяя его.
 * Возвращает 0 при переполнении размера или нехватке памяти.
 */
static int array_append(IntArray *array, int value)
{
    if (array->size == array->capacity) {
        size_t new_capacity;
        int *new_data;

        if (array->capacity == 0) {
            new_capacity = INITIAL_ARRAY_CAPACITY;
        } else {
            if (array->capacity > SIZE_MAX / 2U) {
                return 0;
            }
            new_capacity = array->capacity * 2U;
        }
        if (new_capacity > SIZE_MAX / sizeof(int)) {
            return 0;
        }

        new_data = realloc(array->data, new_capacity * sizeof(int));
        if (new_data == NULL) {
            return 0;
        }
        array->data = new_data;
        array->capacity = new_capacity;
    }

    array->data[array->size] = value;
    array->size++;
    return 1;
}

/* Освобождает массив. */
static void array_destroy(IntArray *array)
{
    free(array->data);
    array->data = NULL;
    array->size = 0;
    array->capacity = 0;
}

/*
 * Читает весь файл в динамический буфер и завершает его нулём.
 * Возвращает NULL при ошибке; сообщение об ошибке печатается здесь.
 */
static char *read_file(const char *path)
{
    FILE *file;
    char *buffer;
    size_t capacity = FILE_BUFFER_CAPACITY;
    size_t length = 0;

    file = fopen(path, "rb");
    if (file == NULL) {
        fprintf(stderr, "Error: cannot open file '%s': %s\n", path,
                strerror(errno));
        return NULL;
    }

    buffer = malloc(capacity + 1U);
    if (buffer == NULL) {
        fprintf(stderr, "Error: not enough memory to read the file.\n");
        fclose(file);
        return NULL;
    }

    for (;;) {
        size_t bytes_read;

        if (length == capacity) {
            size_t new_capacity;
            char *new_buffer;

            if (capacity > (SIZE_MAX - 1U) / 2U) {
                fprintf(stderr, "Error: input file is too large.\n");
                free(buffer);
                fclose(file);
                return NULL;
            }
            new_capacity = capacity * 2U;
            new_buffer = realloc(buffer, new_capacity + 1U);
            if (new_buffer == NULL) {
                fprintf(stderr, "Error: not enough memory to read the file.\n");
                free(buffer);
                fclose(file);
                return NULL;
            }
            buffer = new_buffer;
            capacity = new_capacity;
        }

        bytes_read = fread(buffer + length, 1U, capacity - length, file);
        length += bytes_read;
        if (bytes_read == 0) {
            if (ferror(file)) {
                fprintf(stderr, "Error: cannot read file '%s'.\n", path);
                free(buffer);
                fclose(file);
                return NULL;
            }
            break;
        }
    }

    if (fclose(file) != 0) {
        fprintf(stderr, "Error: cannot close file '%s': %s\n", path,
                strerror(errno));
        free(buffer);
        return NULL;
    }

    if (memchr(buffer, '\0', length) != NULL) {
        fprintf(stderr, "Error: file '%s' contains a NUL byte.\n", path);
        free(buffer);
        return NULL;
    }
    buffer[length] = '\0';
    return buffer;
}

/*
 * Разбирает строку с целыми числами. Разделители — любые пробельные
 * символы. Проверяются лишние символы и диапазон INT_MIN..INT_MAX.
 * Возвращает 1 при успехе и 0 при ошибке.
 */
static int parse_numbers(const char *text, IntArray *numbers)
{
    const char *cursor = text;

    while (*cursor != '\0') {
        char *end = NULL;
        long value;

        while (isspace((unsigned char)*cursor)) {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }

        errno = 0;
        value = strtol(cursor, &end, 10);
        if (end == cursor) {
            fprintf(stderr,
                    "Error: invalid character at position %zu (expected an integer).\n",
                    (size_t)(cursor - text) + 1U);
            return 0;
        }
        if (errno == ERANGE || value < INT_MIN || value > INT_MAX) {
            fprintf(stderr,
                    "Error: integer at position %zu is outside the range INT_MIN..INT_MAX.\n",
                    (size_t)(cursor - text) + 1U);
            return 0;
        }
        if (*end != '\0' && !isspace((unsigned char)*end)) {
            fprintf(stderr, "Error: invalid character '%c' after an integer.\n", *end);
            return 0;
        }

        if (!array_append(numbers, (int)value)) {
            fprintf(stderr, "Error: not enough memory for the input numbers.\n");
            return 0;
        }
        cursor = end;
    }

    if (numbers->size == 0) {
        fprintf(stderr, "Error: no integers in the input.\n");
        return 0;
    }
    return 1;
}

/* Меняет два целых числа местами. */
static void swap(int *first, int *second)
{
    int temporary = *first;

    *first = *second;
    *second = temporary;
}

/*
 * Возвращает 1, если candidate должен стоять выше current в куче.
 * Для Max Heap лучше большее значение, для Min Heap — меньшее.
 */
static int is_better(int candidate, int current, int max_heap)
{
    if (max_heap) {
        return candidate > current;
    }
    return candidate < current;
}

/*
 * Восстанавливает свойство кучи в поддереве с корнем root.
 * Реализация итеративная: вместо рекурсии индекс текущего узла
 * переносится вниз по дереву.
 *
 * Формулы индексов:
 *     left   = 2 * i + 1
 *     right  = 2 * i + 2
 *     parent = (i - 1) / 2   (только для i > 0)
 */
static void heapify(int *array, size_t size, size_t root, int max_heap)
{
    size_t current = root;

    while (current < size) {
        size_t left = 2U * current + 1U;
        size_t right = left + 1U;
        size_t best = current;

        if (left < size && is_better(array[left], array[best], max_heap)) {
            best = left;
        }
        if (right < size && is_better(array[right], array[best], max_heap)) {
            best = right;
        }
        if (best == current) {
            break;
        }

        swap(&array[current], &array[best]);
        current = best;
    }
}

/*
 * Строит бинарную кучу за O(n): обрабатывает внутренние узлы
 * от последнего родителя к корню.
 */
static void build_heap(int *array, size_t size, int max_heap)
{
    size_t i = size / 2U;

    while (i > 0) {
        i--;
        heapify(array, size, i, max_heap);
    }
}

/*
 * Пирамидальная сортировка.
 * Max Heap даёт возрастающий порядок, Min Heap — убывающий.
 * Дополнительная память алгоритма — O(1).
 */
static void heap_sort(int *array, size_t size, int max_heap)
{
    size_t end;

    if (size < 2U) {
        return;
    }

    build_heap(array, size, max_heap);

    end = size;
    while (end > 1U) {
        /*
         * Корень кучи — максимум (для Max Heap) или минимум (для Min Heap).
         * Переносим его в конец неотсортированной части и восстанавливаем
         * кучу на оставшемся префиксе.
         */
        swap(&array[0], &array[end - 1U]);
        end--;
        heapify(array, end, 0, max_heap);
    }
}

/* Печатает массив через пробел. */
static void print_numbers(const IntArray *numbers)
{
    size_t i;

    for (i = 0; i < numbers->size; i++) {
        if (i > 0) {
            putchar(' ');
        }
        printf("%d", numbers->data[i]);
    }
    putchar('\n');
}

/* Печатает справку. */
static void print_help(const char *program)
{
    printf("Usage:\n");
    printf("  %s --max \"N1 N2 ...\"\n", program);
    printf("  %s --min \"N1 N2 ...\"\n", program);
    printf("  %s --max -f FILE\n", program);
    printf("  %s --min -f FILE\n\n", program);
    printf("Options:\n");
    printf("  --max       Max Heap: sort in ascending order\n");
    printf("  --min       Min Heap: sort in descending order\n");
    printf("  -f FILE     read integers from FILE\n");
    printf("  --help      show this help\n\n");
    printf("Numbers may be separated by spaces, tabs and newlines.\n");
    printf("Exactly one of --max and --min must be specified.\n");
}

/* Распознаёт строку, начинающуюся с отрицательного числа. */
static int looks_like_numeric_source(const char *argument)
{
    return argument[0] == '-' && argument[1] != '\0' &&
           isdigit((unsigned char)argument[1]);
}

/*
 * Разбирает аргументы командной строки.
 * Возвращает 1 при успехе и 0 при ошибке. *help устанавливается в 1,
 * если запрошена справка.
 */
static int parse_arguments(int argc, char *argv[], SortMode *mode,
                           const char **string_input, const char **file_path,
                           int *help)
{
    int i;

    *mode = MODE_NONE;
    *string_input = NULL;
    *file_path = NULL;
    *help = 0;

    for (i = 1; i < argc; i++) {
        const char *argument = argv[i];

        if (strcmp(argument, "--help") == 0) {
            *help = 1;
            return 1;
        }
        if (strcmp(argument, "--max") == 0 || strcmp(argument, "--min") == 0) {
            SortMode requested = (strcmp(argument, "--max") == 0)
                                     ? MODE_MAX
                                     : MODE_MIN;

            if (*mode != MODE_NONE) {
                fprintf(stderr,
                        "Error: sorting mode is specified more than once "
                        "(use only one of --max and --min).\n");
                return 0;
            }
            *mode = requested;
            continue;
        }
        if (strcmp(argument, "-f") == 0) {
            if (*file_path != NULL) {
                fprintf(stderr, "Error: -f is specified more than once.\n");
                return 0;
            }
            if (*string_input != NULL) {
                fprintf(stderr,
                        "Error: cannot use both a file and an input string.\n");
                return 0;
            }
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: -f requires a file path.\n");
                return 0;
            }
            i++;
            *file_path = argv[i];
            continue;
        }
        if (argument[0] == '-' && argument[1] == '-') {
            fprintf(stderr, "Error: unknown option '%s'.\n", argument);
            return 0;
        }
        if (argument[0] == '-' && !looks_like_numeric_source(argument)) {
            fprintf(stderr, "Error: unknown option '%s'.\n", argument);
            return 0;
        }

        if (*file_path != NULL) {
            fprintf(stderr, "Error: cannot use both a file and an input string.\n");
            return 0;
        }
        if (*string_input != NULL) {
            fprintf(stderr, "Error: more than one input string is specified.\n");
            return 0;
        }
        *string_input = argument;
    }

    if (*mode == MODE_NONE) {
        fprintf(stderr, "Error: no sorting mode. Use --max or --min.\n");
        return 0;
    }
    if (*string_input == NULL && *file_path == NULL) {
        fprintf(stderr, "Error: no input data. Pass a string or use -f FILE.\n");
        return 0;
    }
    return 1;
}

int main(int argc, char *argv[])
{
    SortMode mode;
    const char *string_input;
    const char *file_path;
    const char *text;
    char *file_text = NULL;
    IntArray numbers;
    int help;
    int max_heap;

    if (!parse_arguments(argc, argv, &mode, &string_input, &file_path, &help)) {
        fprintf(stderr, "Try '%s --help' for usage.\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (help) {
        print_help(argv[0]);
        return EXIT_SUCCESS;
    }

    if (file_path != NULL) {
        file_text = read_file(file_path);
        if (file_text == NULL) {
            return EXIT_FAILURE;
        }
        text = file_text;
    } else {
        text = string_input;
    }

    array_init(&numbers);
    if (!parse_numbers(text, &numbers)) {
        free(file_text);
        array_destroy(&numbers);
        return EXIT_FAILURE;
    }

    max_heap = (mode == MODE_MAX);
    heap_sort(numbers.data, numbers.size, max_heap);
    print_numbers(&numbers);

    array_destroy(&numbers);
    free(file_text);
    return EXIT_SUCCESS;
}
