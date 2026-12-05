/*
 * program_05_01.c — учебный менеджер паролей на стеке.
 *
 * Стек хранится в динамическом массиве структур Password. При заполнении
 * массив расширяется через realloc(); при завершении освобождается free().
 * Данные существуют только в оперативной памяти и не предназначены для
 * хранения настоящих паролей.
 *
 * Сборка:
 *     make -f make_05_01.mk
 *
 * Запуск:
 *     ./program_05_01
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SERVICE_SIZE  64U
#define LOGIN_SIZE    64U
#define PASSWORD_SIZE 128U

/* Начальная ёмкость стека. При заполнении она удваивается. */
#define STACK_INITIAL_CAPACITY 4U

typedef struct {
    char service[SERVICE_SIZE];
    char login[LOGIN_SIZE];
    char password[PASSWORD_SIZE];
} Password;

typedef struct {
    Password *data;
    size_t size;
    size_t capacity;
} Stack;

typedef enum {
    INPUT_OK = 0,
    INPUT_EOF,       /* конец файла или поток закрыт */
    INPUT_TOO_LONG,  /* строка не поместилась в буфер */
    INPUT_ERROR      /* ошибка чтения потока */
} InputResult;

/*
 * Выводит приглашение (если оно задано) и читает одну строку.
 *
 * Перевод строки удаляется. Если строка длиннее буфера, остаток строки
 * дочитывается и отбрасывается, а функция возвращает INPUT_TOO_LONG:
 * так следующее чтение начинается с новой строки, а не с хвоста старой.
 */
static InputResult read_input(const char *prompt, char *buffer, size_t size)
{
    char *newline;
    int ch;

    if (prompt != NULL) {
        printf("%s", prompt);
        fflush(stdout);
    }

    if (fgets(buffer, (int)size, stdin) == NULL) {
        if (ferror(stdin)) {
            return INPUT_ERROR;
        }
        if (prompt != NULL) {
            putchar('\n');
        }
        return INPUT_EOF;
    }

    newline = strchr(buffer, '\n');
    if (newline != NULL) {
        *newline = '\0';
        if (newline > buffer && newline[-1] == '\r') {
            newline[-1] = '\0';
        }
        return INPUT_OK;
    }

    /*
     * Перевод строки не попал в буфер. Значит, либо строка заполнила буфер
     * ровно, либо она длиннее. Проверяем следующий символ.
     */
    ch = getchar();
    if (ch == '\n') {
        size_t len = strlen(buffer);

        if (len > 0 && buffer[len - 1] == '\r') {
            buffer[len - 1] = '\0';
        }
        return INPUT_OK;
    }
    if (ch == EOF) {
        if (ferror(stdin)) {
            return INPUT_ERROR;
        }
        return INPUT_OK; /* последняя строка файла без перевода строки */
    }

    while (ch != '\n' && ch != EOF) {
        ch = getchar();
    }
    return INPUT_TOO_LONG;
}

/*
 * Читает обязательное непустое поле.
 * Возвращает 0 при успехе, -1 при EOF и -2 при некорректном вводе.
 */
static int read_required_field(const char *prompt, char *destination,
                               size_t destination_size)
{
    InputResult result = read_input(prompt, destination, destination_size);

    if (result == INPUT_EOF) {
        return -1;
    }
    if (result == INPUT_ERROR) {
        fprintf(stderr, "Error: failed to read input.\n");
        return -2;
    }
    if (result == INPUT_TOO_LONG) {
        fprintf(stderr, "Error: the value is too long (maximum %zu characters).\n",
                destination_size - 1U);
        return -2;
    }
    if (destination[0] == '\0') {
        fprintf(stderr, "Error: the value cannot be empty.\n");
        return -2;
    }
    return 0;
}

/* Инициализирует пустой стек с начальным динамическим массивом. */
static int stack_init(Stack *stack)
{
    stack->data = NULL;
    stack->size = 0;
    stack->capacity = 0;

    if (STACK_INITIAL_CAPACITY > SIZE_MAX / sizeof(Password)) {
        return 0;
    }

    stack->data = malloc(STACK_INITIAL_CAPACITY * sizeof(Password));
    if (stack->data == NULL) {
        return 0;
    }
    stack->capacity = STACK_INITIAL_CAPACITY;
    return 1;
}

/* Проверяет, пуст ли стек. */
static int stack_is_empty(const Stack *stack)
{
    return stack->size == 0;
}

/*
 * Увеличивает ёмкость стека вдвое.
 * Возвращает 1 при успехе и 0, если память выделить не удалось либо
 * вычисление нового размера привело бы к переполнению size_t.
 */
static int stack_grow(Stack *stack)
{
    size_t new_capacity;
    Password *new_data;

    if (stack->capacity > SIZE_MAX / 2U) {
        return 0;
    }
    new_capacity = stack->capacity * 2U;
    if (new_capacity > SIZE_MAX / sizeof(Password)) {
        return 0;
    }

    new_data = realloc(stack->data, new_capacity * sizeof(Password));
    if (new_data == NULL) {
        /* Старый массив и его содержимое остаются нетронутыми. */
        return 0;
    }
    stack->data = new_data;
    stack->capacity = new_capacity;
    return 1;
}

/* Кладёт запись на вершину стека. */
static int stack_push(Stack *stack, const Password *password)
{
    if (stack->size == stack->capacity) {
        if (!stack_grow(stack)) {
            return 0;
        }
    }
    stack->data[stack->size] = *password;
    stack->size++;
    return 1;
}

/*
 * Снимает верхнюю запись и копирует её в *password.
 * Возвращает 0, если стек пуст.
 */
static int stack_pop(Stack *stack, Password *password)
{
    if (stack_is_empty(stack)) {
        return 0;
    }
    stack->size--;
    *password = stack->data[stack->size];
    return 1;
}

/* Возвращает указатель на верхнюю запись или NULL для пустого стека. */
static const Password *stack_peek(const Stack *stack)
{
    if (stack_is_empty(stack)) {
        return NULL;
    }
    return &stack->data[stack->size - 1U];
}

/* Печатает одну запись в едином формате. */
static void print_password(const Password *password)
{
    printf("  Service : %s\n", password->service);
    printf("  Login   : %s\n", password->login);
    printf("  Password: %s\n", password->password);
}

/* Печатает все записи от вершины стека к основанию. */
static void stack_print(const Stack *stack)
{
    size_t i;

    if (stack_is_empty(stack)) {
        printf("Stack is empty.\n");
        return;
    }

    printf("Stack contents (top -> bottom):\n");
    i = stack->size;
    while (i > 0) {
        i--;
        printf("[%zu]\n", stack->size - i);
        print_password(&stack->data[i]);
    }
}

/*
 * Ищет все записи с точным совпадением service.
 * Печатает каждое совпадение и возвращает их количество.
 * Порядок элементов стека не меняется.
 */
static size_t stack_search(const Stack *stack, const char *service)
{
    size_t matches = 0;
    size_t i;

    for (i = stack->size; i > 0; i--) {
        const Password *password = &stack->data[i - 1U];

        if (strcmp(password->service, service) == 0) {
            matches++;
            printf("Match %zu (stack position %zu):\n", matches, stack->size - i + 1U);
            print_password(password);
        }
    }
    return matches;
}

/* Освобождает массив стека и обнуляет его служебные поля. */
static void stack_destroy(Stack *stack)
{
    free(stack->data);
    stack->data = NULL;
    stack->size = 0;
    stack->capacity = 0;
}

/* Разбирает пункт меню: принимает только целое число от 0 до 5. */
static int parse_menu_choice(const char *line, int *choice)
{
    char *end = NULL;
    long value;

    errno = 0;
    value = strtol(line, &end, 10);
    if (end == line || errno == ERANGE) {
        return 0;
    }
    while (*end != '\0' && isspace((unsigned char)*end)) {
        end++;
    }
    if (*end != '\0' || value < 0 || value > 5) {
        return 0;
    }
    *choice = (int)value;
    return 1;
}

/* Печатает меню. */
static void print_menu(void)
{
    printf("\n===== PASSWORD KEEPER =====\n");
    printf("       Stack-based\n\n");
    printf("1. Add password (push)\n");
    printf("2. Remove password (pop)\n");
    printf("3. View top (peek)\n");
    printf("4. Show all passwords\n");
    printf("5. Search password\n");
    printf("0. Exit\n\n");
}

/*
 * Запрашивает три поля и добавляет запись.
 * Возвращает -1 только при EOF, чтобы main мог корректно завершиться.
 */
static int add_password(Stack *stack)
{
    Password password;
    int result;

    result = read_required_field("Service: ", password.service,
                                 sizeof(password.service));
    if (result != 0) {
        return result;
    }
    result = read_required_field("Login: ", password.login,
                                 sizeof(password.login));
    if (result != 0) {
        return result;
    }
    result = read_required_field("Password: ", password.password,
                                 sizeof(password.password));
    if (result != 0) {
        return result;
    }

    if (!stack_push(stack, &password)) {
        fprintf(stderr, "Error: cannot allocate memory for a new record.\n");
        return 0;
    }
    printf("Record added. Stack size: %zu.\n", stack->size);
    return 0;
}

/* Обрабатывает поиск; возвращает -1 при EOF. */
static int search_password(const Stack *stack)
{
    char service[SERVICE_SIZE];
    size_t matches;
    int result;

    result = read_required_field("Service to search: ", service, sizeof(service));
    if (result != 0) {
        return result;
    }

    matches = stack_search(stack, service);
    if (matches == 0) {
        printf("No matching records.\n");
    } else {
        printf("Found records: %zu.\n", matches);
    }
    return 0;
}

int main(void)
{
    Stack stack;
    int running = 1;
    int exit_code = EXIT_SUCCESS;

    if (!stack_init(&stack)) {
        fprintf(stderr, "Error: cannot allocate the initial stack array.\n");
        return EXIT_FAILURE;
    }

    while (running) {
        char line[32];
        InputResult input_result;
        int choice;

        print_menu();
        input_result = read_input("Select: ", line, sizeof(line));
        if (input_result == INPUT_EOF) {
            printf("\nInput closed. Exiting.\n");
            break;
        }
        if (input_result == INPUT_ERROR) {
            fprintf(stderr, "Error: failed to read input.\n");
            exit_code = EXIT_FAILURE;
            break;
        }
        if (input_result == INPUT_TOO_LONG || !parse_menu_choice(line, &choice)) {
            printf("Invalid menu item. Enter a number from 0 to 5.\n");
            continue;
        }

        switch (choice) {
        case 1:
            if (add_password(&stack) == -1) {
                printf("\nInput closed. Exiting.\n");
                running = 0;
            }
            break;
        case 2: {
            Password removed;

            if (stack_pop(&stack, &removed)) {
                printf("Removed top record:\n");
                print_password(&removed);
            } else {
                printf("Stack is empty. Nothing to remove.\n");
            }
            break;
        }
        case 3: {
            const Password *top = stack_peek(&stack);

            if (top == NULL) {
                printf("Stack is empty. Nothing to view.\n");
            } else {
                printf("Top record:\n");
                print_password(top);
            }
            break;
        }
        case 4:
            stack_print(&stack);
            break;
        case 5:
            if (search_password(&stack) == -1) {
                printf("\nInput closed. Exiting.\n");
                running = 0;
            }
            break;
        case 0:
            printf("Goodbye.\n");
            running = 0;
            break;
        default:
            /* Сюда попасть нельзя: parse_menu_choice проверяет диапазон. */
            break;
        }
    }

    stack_destroy(&stack);
    return exit_code;
}
