/*
 * program_05_02.c — учебный менеджер паролей на двусвязном списке.
 *
 * Каждая запись хранится в отдельном узле, выделенном через malloc().
 * Список не использует массив для хранения элементов. Данные существуют
 * только в оперативной памяти и не предназначены для настоящих паролей.
 *
 * Сборка:
 *     make -f make_05_02.mk
 *
 * Запуск:
 *     ./program_05_02
 */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SERVICE_SIZE  64U
#define LOGIN_SIZE    64U
#define PASSWORD_SIZE 128U

typedef struct {
    char service[SERVICE_SIZE];
    char login[LOGIN_SIZE];
    char password[PASSWORD_SIZE];
} Password;

typedef struct Node {
    Password data;
    struct Node *prev;
    struct Node *next;
} Node;

typedef struct {
    Node *head;
    Node *tail;
    Node *current;
    size_t size;
} PasswordList;

typedef enum {
    INPUT_OK = 0,
    INPUT_EOF,
    INPUT_TOO_LONG,
    INPUT_ERROR
} InputResult;

/*
 * Читает одну строку (не более size - 1 символов) и удаляет перевод строки.
 * Слишком длинная строка дочитывается до конца, чтобы её хвост не попал
 * в следующее поле ввода.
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
        return INPUT_OK;
    }

    while (ch != '\n' && ch != EOF) {
        ch = getchar();
    }
    return INPUT_TOO_LONG;
}

/*
 * Читает обязательное непустое поле.
 * 0 — успех, -1 — EOF, -2 — некорректное значение.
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

/* Создаёт пустой список. */
static void list_init(PasswordList *list)
{
    list->head = NULL;
    list->tail = NULL;
    list->current = NULL;
    list->size = 0;
}

/* Проверяет, пуст ли список. */
static int list_is_empty(const PasswordList *list)
{
    return list->head == NULL;
}

/* Печатает одну запись в едином формате. */
static void print_password(const Password *password)
{
    printf("  Service : %s\n", password->service);
    printf("  Login   : %s\n", password->login);
    printf("  Password: %s\n", password->password);
}

/*
 * Добавляет запись в конец списка.
 * Новый элемент становится текущим. Возвращает 0 при нехватке памяти.
 */
static int list_add(PasswordList *list, const Password *password)
{
    Node *node = malloc(sizeof(*node));

    if (node == NULL) {
        return 0;
    }

    node->data = *password;
    node->prev = list->tail;
    node->next = NULL;

    if (list->tail != NULL) {
        list->tail->next = node;
    } else {
        list->head = node; /* список был пуст */
    }
    list->tail = node;
    list->current = node;
    list->size++;
    return 1;
}

/*
 * Удаляет текущий элемент.
 *
 * После удаления текущим становится следующий элемент, если он есть,
 * иначе предыдущий. Для единственного элемента все указатели обнуляются.
 * Возвращает 0 для пустого списка.
 */
static int list_remove_current(PasswordList *list, Password *removed)
{
    Node *node = list->current;
    Node *new_current;

    if (node == NULL) {
        return 0;
    }

    *removed = node->data;
    new_current = (node->next != NULL) ? node->next : node->prev;

    if (node->prev != NULL) {
        node->prev->next = node->next;
    } else {
        list->head = node->next;
    }
    if (node->next != NULL) {
        node->next->prev = node->prev;
    } else {
        list->tail = node->prev;
    }

    list->current = new_current;
    list->size--;
    free(node);

    if (list->size == 0) {
        list->head = NULL;
        list->tail = NULL;
        list->current = NULL;
    }
    return 1;
}

/*
 * Заменяет данные текущего элемента.
 * Возвращает 0, если текущего элемента нет.
 */
static int list_edit_current(PasswordList *list, const Password *password)
{
    if (list->current == NULL) {
        return 0;
    }
    list->current->data = *password;
    return 1;
}

/* Переходит к следующему элементу. Возвращает 0, если перехода нет. */
static int list_next(PasswordList *list)
{
    if (list->current == NULL || list->current->next == NULL) {
        return 0;
    }
    list->current = list->current->next;
    return 1;
}

/* Переходит к предыдущему элементу. Возвращает 0, если перехода нет. */
static int list_prev(PasswordList *list)
{
    if (list->current == NULL || list->current->prev == NULL) {
        return 0;
    }
    list->current = list->current->prev;
    return 1;
}

/*
 * Ищет все элементы с точным совпадением service.
 *
 * Печатает все совпадения и делает текущим первое из них. Если совпадений
 * нет, текущий элемент не меняется. Возвращает число найденных записей.
 */
static size_t list_search(PasswordList *list, const char *service)
{
    Node *node;
    Node *first_match = NULL;
    size_t matches = 0;
    size_t index = 0;

    for (node = list->head; node != NULL; node = node->next) {
        index++;
        if (strcmp(node->data.service, service) == 0) {
            if (first_match == NULL) {
                first_match = node;
            }
            matches++;
            printf("Match %zu (list position %zu):\n", matches, index);
            print_password(&node->data);
        }
    }

    if (first_match != NULL) {
        list->current = first_match;
    }
    return matches;
}

/* Печатает все элементы от head к tail и отмечает текущий. */
static void list_print(const PasswordList *list)
{
    const Node *node;
    size_t index = 0;

    if (list_is_empty(list)) {
        printf("List is empty.\n");
        return;
    }

    printf("List contents (head -> tail):\n");
    for (node = list->head; node != NULL; node = node->next) {
        index++;
        printf("[%zu]%s\n", index, (node == list->current) ? " (current)" : "");
        print_password(&node->data);
    }
}

/* Освобождает все узлы списка и обнуляет указатели. */
static void list_destroy(PasswordList *list)
{
    Node *node = list->head;

    while (node != NULL) {
        Node *next = node->next;

        free(node);
        node = next;
    }
    list->head = NULL;
    list->tail = NULL;
    list->current = NULL;
    list->size = 0;
}

/* Разбирает пункт меню: целое число от 0 до 7 без лишних символов. */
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
    if (*end != '\0' || value < 0 || value > 7) {
        return 0;
    }
    *choice = (int)value;
    return 1;
}

/* Печатает текущую запись; для пустого списка выводит пояснение. */
static void print_current(const PasswordList *list)
{
    printf("Current item:\n");
    if (list->current == NULL) {
        printf("  (no records)\n");
        return;
    }
    printf("Service: %s\n", list->current->data.service);
    printf("Login: %s\n", list->current->data.login);
    printf("Password: %s\n", list->current->data.password);
}

/* Печатает заголовок, текущую запись и меню. */
static void print_menu(const PasswordList *list)
{
    printf("\n===== PASSWORD KEEPER =====\n");
    printf("     Doubly linked list\n\n");
    print_current(list);
    printf("\n1. Add password\n");
    printf("2. Remove current password\n");
    printf("3. Edit current password\n");
    printf("4. Previous item\n");
    printf("5. Next item\n");
    printf("6. Search password\n");
    printf("7. Show all passwords\n");
    printf("0. Exit\n\n");
}

/*
 * Запрашивает три поля и добавляет запись в конец списка.
 * Возвращает -1 только при EOF.
 */
static int add_password(PasswordList *list)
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

    if (!list_add(list, &password)) {
        fprintf(stderr, "Error: cannot allocate memory for a new node.\n");
        return 0;
    }
    printf("Record added. List size: %zu.\n", list->size);
    return 0;
}

/*
 * Редактирует текущую запись. Пустая строка оставляет поле без изменений.
 * Возвращает -1 только при EOF.
 */
static int edit_current(PasswordList *list)
{
    Password updated;
    char service[SERVICE_SIZE];
    char login[LOGIN_SIZE];
    char password[PASSWORD_SIZE];
    InputResult input_result;

    if (list->current == NULL) {
        printf("List is empty. Nothing to edit.\n");
        return 0;
    }

    printf("Edit current record (empty input keeps the old value).\n");
    printf("Service [%s]: ", list->current->data.service);
    input_result = read_input(NULL, service, sizeof(service));
    if (input_result == INPUT_EOF) {
        return -1;
    }
    if (input_result != INPUT_OK) {
        fprintf(stderr, "Error: invalid service value.\n");
        return -2;
    }

    printf("Login [%s]: ", list->current->data.login);
    input_result = read_input(NULL, login, sizeof(login));
    if (input_result == INPUT_EOF) {
        return -1;
    }
    if (input_result != INPUT_OK) {
        fprintf(stderr, "Error: invalid login value.\n");
        return -2;
    }

    printf("Password [%s]: ", list->current->data.password);
    input_result = read_input(NULL, password, sizeof(password));
    if (input_result == INPUT_EOF) {
        return -1;
    }
    if (input_result != INPUT_OK) {
        fprintf(stderr, "Error: invalid password value.\n");
        return -2;
    }

    updated = list->current->data;
    if (service[0] != '\0') {
        memcpy(updated.service, service, sizeof(updated.service));
    }
    if (login[0] != '\0') {
        memcpy(updated.login, login, sizeof(updated.login));
    }
    if (password[0] != '\0') {
        memcpy(updated.password, password, sizeof(updated.password));
    }

    if (list_edit_current(list, &updated)) {
        printf("Current record updated.\n");
    }
    return 0;
}

/* Ищет записи; возвращает -1 только при EOF. */
static int search_password(PasswordList *list)
{
    char service[SERVICE_SIZE];
    size_t matches;
    int result;

    result = read_required_field("Service to search: ", service, sizeof(service));
    if (result != 0) {
        return result;
    }

    matches = list_search(list, service);
    if (matches == 0) {
        printf("No matching records.\n");
    } else {
        printf("Found records: %zu. Current item is the first match.\n", matches);
    }
    return 0;
}

int main(void)
{
    PasswordList list;
    int running = 1;
    int exit_code = EXIT_SUCCESS;

    list_init(&list);

    while (running) {
        char line[32];
        InputResult input_result;
        int choice;

        print_menu(&list);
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
            printf("Invalid menu item. Enter a number from 0 to 7.\n");
            continue;
        }

        switch (choice) {
        case 1:
            if (add_password(&list) == -1) {
                printf("\nInput closed. Exiting.\n");
                running = 0;
            }
            break;
        case 2: {
            Password removed;

            if (list_remove_current(&list, &removed)) {
                printf("Removed current record:\n");
                print_password(&removed);
                if (list_is_empty(&list)) {
                    printf("List is now empty.\n");
                }
            } else {
                printf("List is empty. Nothing to remove.\n");
            }
            break;
        }
        case 3:
            if (edit_current(&list) == -1) {
                printf("\nInput closed. Exiting.\n");
                running = 0;
            }
            break;
        case 4:
            if (list_is_empty(&list)) {
                printf("List is empty.\n");
            } else if (list_prev(&list)) {
                printf("Moved to previous item.\n");
            } else {
                printf("Already at the first item.\n");
            }
            break;
        case 5:
            if (list_is_empty(&list)) {
                printf("List is empty.\n");
            } else if (list_next(&list)) {
                printf("Moved to next item.\n");
            } else {
                printf("Already at the last item.\n");
            }
            break;
        case 6:
            if (search_password(&list) == -1) {
                printf("\nInput closed. Exiting.\n");
                running = 0;
            }
            break;
        case 7:
            list_print(&list);
            break;
        case 0:
            printf("Goodbye.\n");
            running = 0;
            break;
        default:
            /* parse_menu_choice не пропускает значения вне диапазона. */
            break;
        }
    }

    list_destroy(&list);
    return exit_code;
}
