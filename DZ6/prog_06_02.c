/*
 * prog_06_02.c
 *
 * Именованный канал (FIFO) и безопасная обработка сигналов.
 *
 * Запуск:
 *   ./prog_06_02 r /tmp/chat_fifo    # читатель
 *   ./prog_06_02 w /tmp/chat_fifo    # писатель
 *
 * Оба режима вызывают mkfifo(). Если путь уже существует, проверяется, что
 * это именно FIFO (а не обычный файл и не символическая ссылка). Создавший
 * FIFO процесс запоминает inode/устройство и при завершении удаляет путь
 * только если он всё ещё указывает на тот же FIFO. Чужой файл никогда не
 * удаляется; заранее существовавший FIFO тоже остаётся на месте.
 *
 * Сигналы обрабатываются через отдельный неблокирующий pipe: обработчик
 * пишет туда номер сигнала, а основной цикл (poll) печатает сообщение.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define IO_BUFFER_SIZE 4096U
#define FIFO_MODE 0600

static volatile sig_atomic_t g_signal_write_fd = -1;
static volatile sig_atomic_t g_stop_signal = 0;

static const int k_handled_signals[] = {
    SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2
};

enum role {
    ROLE_READER,
    ROLE_WRITER
};

struct fifo_info {
    bool created_here;
    dev_t device;
    ino_t inode;
};

static const char *role_name(enum role role)
{
    return role == ROLE_READER ? "читатель" : "писатель";
}

static const char *signal_name(int signo)
{
    switch (signo) {
    case SIGINT:  return "SIGINT";
    case SIGTERM: return "SIGTERM";
    case SIGHUP:  return "SIGHUP";
    case SIGQUIT: return "SIGQUIT";
    case SIGUSR1: return "SIGUSR1";
    case SIGUSR2: return "SIGUSR2";
    default:      return "неизвестный сигнал";
    }
}

static bool is_terminating_signal(int signo)
{
    return signo == SIGINT || signo == SIGTERM ||
           signo == SIGHUP || signo == SIGQUIT;
}

/* Обработчик: только async-signal-safe действия. */
static void signal_handler(int signo)
{
    int saved_errno = errno;
    unsigned char byte = (unsigned char)signo;
    int fd = (int)g_signal_write_fd;
    ssize_t written;

    if (fd >= 0) {
        written = write(fd, &byte, 1U);
        (void)written;
    }

    if (is_terminating_signal(signo)) {
        g_stop_signal = signo;
    }

    errno = saved_errno;
}

static void install_signal_handlers(void)
{
    struct sigaction action;
    struct sigaction ignored;
    size_t i;

    memset(&action, 0, sizeof(action));
    action.sa_handler = signal_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;

    for (i = 0; i < sizeof(k_handled_signals) / sizeof(k_handled_signals[0]); ++i) {
        if (sigaction(k_handled_signals[i], &action, NULL) == -1) {
            fprintf(stderr,
                    "Предупреждение: не удалось установить обработчик %s: %s\n",
                    signal_name(k_handled_signals[i]), strerror(errno));
        }
    }

    memset(&ignored, 0, sizeof(ignored));
    ignored.sa_handler = SIG_IGN;
    sigemptyset(&ignored.sa_mask);
    if (sigaction(SIGPIPE, &ignored, NULL) == -1) {
        fprintf(stderr, "Предупреждение: не удалось игнорировать SIGPIPE: %s\n",
                strerror(errno));
    }
}

static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);

    if (flags == -1) {
        return -1;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int make_signal_pipe(int fds[2])
{
    if (pipe(fds) == -1) {
        return -1;
    }

    if (set_nonblocking(fds[0]) == -1 || set_nonblocking(fds[1]) == -1) {
        int saved_errno = errno;
        close(fds[0]);
        close(fds[1]);
        errno = saved_errno;
        return -1;
    }

    return 0;
}

static void close_fd(int *fd)
{
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

static void drain_signal_pipe(int fd, const char *who)
{
    for (;;) {
        unsigned char byte;
        ssize_t n = read(fd, &byte, 1U);

        if (n == 1) {
            int signo = (int)byte;

            fprintf(stderr, "[%s] получен %s (%d): %s\n", who,
                    signal_name(signo), signo,
                    is_terminating_signal(signo)
                        ? "завершаю работу"
                        : "продолжаю работу");
            continue;
        }
        if (n == 0) {
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }

        fprintf(stderr, "[%s] ошибка чтения сигнального pipe: %s\n",
                who, strerror(errno));
        return;
    }
}

/* Создаёт FIFO или проверяет уже существующий объект. Существующий
 * обычный файл/каталог/символическая ссылка отвергаются. */
static int ensure_fifo(const char *path, struct fifo_info *info)
{
    struct stat st;

    memset(info, 0, sizeof(*info));

    if (mkfifo(path, FIFO_MODE) == 0) {
        if (lstat(path, &st) == -1) {
            fprintf(stderr, "Не удалось проверить созданный FIFO %s: %s\n",
                    path, strerror(errno));
            return -1;
        }
        if (!S_ISFIFO(st.st_mode)) {
            fprintf(stderr, "Созданный путь %s не является FIFO\n", path);
            return -1;
        }
        info->created_here = true;
        info->device = st.st_dev;
        info->inode = st.st_ino;
        return 0;
    }

    if (errno != EEXIST) {
        fprintf(stderr, "mkfifo(%s): %s\n", path, strerror(errno));
        return -1;
    }

    /* lstat, а не stat: символическую ссылку нельзя принимать за FIFO. */
    if (lstat(path, &st) == -1) {
        fprintf(stderr, "Не удалось проверить существующий путь %s: %s\n",
                path, strerror(errno));
        return -1;
    }
    if (!S_ISFIFO(st.st_mode)) {
        fprintf(stderr,
                "Путь %s уже существует, но это не FIFO; работа прекращена "
                "(файл не изменяется и не удаляется)\n", path);
        return -1;
    }

    info->created_here = false;
    info->device = st.st_dev;
    info->inode = st.st_ino;
    return 0;
}

/* Открывает FIFO в блокирующем режиме. open() на FIFO ждёт вторую сторону;
 * сигнал прерывает ожидание, после чего проверяется флаг завершения.
 * O_NOFOLLOW защищает от подмены пути символической ссылкой. */
static int open_fifo(const char *path, enum role role,
                     const struct fifo_info *info, int signal_read_fd)
{
    int flags = (role == ROLE_READER ? O_RDONLY : O_WRONLY) | O_NOFOLLOW;
    int fd;
    struct stat st;

    for (;;) {
        if (g_stop_signal != 0) {
            errno = EINTR;
            return -1;
        }

        fd = open(path, flags);
        if (fd != -1) {
            break;
        }
        if (errno == EINTR) {
            /* open() на FIFO ждёт вторую сторону. Показываем накопленные
             * сигналы, не дожидаясь открытия, и при завершающем сигнале
             * выходим из ожидания. */
            drain_signal_pipe(signal_read_fd, role_name(role));
            if (g_stop_signal != 0) {
                errno = EINTR;
                return -1;
            }
            continue;
        }

        fprintf(stderr, "[%s] open(%s): %s\n", role_name(role), path,
                strerror(errno));
        return -1;
    }

    if (fstat(fd, &st) == -1) {
        fprintf(stderr, "[%s] fstat(%s): %s\n", role_name(role), path,
                strerror(errno));
        close(fd);
        return -1;
    }
    if (!S_ISFIFO(st.st_mode)) {
        fprintf(stderr, "[%s] открытый объект %s не является FIFO\n",
                role_name(role), path);
        close(fd);
        errno = EINVAL;
        return -1;
    }
    if (st.st_dev != info->device || st.st_ino != info->inode) {
        /* Путь успели подменить между mkfifo()/lstat() и open(). */
        fprintf(stderr,
                "[%s] путь %s указывает уже на другой объект; работа прекращена\n",
                role_name(role), path);
        close(fd);
        errno = ESTALE;
        return -1;
    }

    return fd;
}

/* Удаляет путь только если этот процесс создал FIFO и путь всё ещё
 * указывает на тот же самый FIFO (совпадают устройство и inode). */
static void remove_owned_fifo(const char *path, const struct fifo_info *info)
{
    struct stat st;

    if (!info->created_here) {
        fprintf(stderr,
                "FIFO %s существовал до запуска — не удаляю его\n", path);
        return;
    }

    if (lstat(path, &st) == -1) {
        if (errno != ENOENT) {
            fprintf(stderr, "Не удалось проверить FIFO перед удалением %s: %s\n",
                    path, strerror(errno));
        }
        return;
    }

    if (!S_ISFIFO(st.st_mode) || st.st_dev != info->device ||
        st.st_ino != info->inode) {
        fprintf(stderr,
                "Путь %s больше не указывает на созданный FIFO — не удаляю\n",
                path);
        return;
    }

    if (unlink(path) == -1) {
        fprintf(stderr, "Не удалось удалить FIFO %s: %s\n", path,
                strerror(errno));
    } else {
        fprintf(stderr, "FIFO %s удалён\n", path);
    }
}

static int write_all(int fd, const void *data, size_t length)
{
    const unsigned char *cursor = data;

    while (length > 0U) {
        ssize_t n = write(fd, cursor, length);

        if (n > 0) {
            cursor += (size_t)n;
            length -= (size_t)n;
            continue;
        }
        if (n == -1 && errno == EINTR) {
            if (g_stop_signal != 0) {
                errno = EINTR;
                return -1;
            }
            continue;
        }
        return -1;
    }
    return 0;
}

/* Перекачивает данные из source_fd в destination_fd, одновременно реагируя
 * на сигналы. Писатель: stdin -> FIFO; читатель: FIFO -> stdout. */
static int pump_data(int source_fd, int destination_fd, enum role role,
                     int signal_read_fd)
{
    unsigned char buffer[IO_BUFFER_SIZE];

    for (;;) {
        struct pollfd fds[2];
        int ready;

        if (g_stop_signal != 0) {
            return 0;
        }

        fds[0].fd = source_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = signal_read_fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        ready = poll(fds, 2, -1);
        if (ready == -1) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[%s] poll: %s\n", role_name(role),
                    strerror(errno));
            return -1;
        }

        if (fds[1].revents & POLLIN) {
            drain_signal_pipe(signal_read_fd, role_name(role));
            if (g_stop_signal != 0) {
                return 0;
            }
        }

        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = read(source_fd, buffer, sizeof(buffer));

            if (n > 0) {
                if (write_all(destination_fd, buffer, (size_t)n) == -1) {
                    if (g_stop_signal != 0) {
                        return 0;
                    }
                    if (errno == EPIPE) {
                        fprintf(stderr,
                                "[%s] другая сторона закрыла приёмник "
                                "(EPIPE); завершаю работу\n", role_name(role));
                    } else {
                        fprintf(stderr, "[%s] write: %s\n", role_name(role),
                                strerror(errno));
                    }
                    return -1;
                }
                continue;
            }

            if (n == 0) {
                if (role == ROLE_WRITER) {
                    fprintf(stderr,
                            "[писатель] EOF на stdin — закрываю FIFO\n");
                } else {
                    fprintf(stderr,
                            "[читатель] писатель закрыл FIFO (EOF)\n");
                }
                return 0;
            }

            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            fprintf(stderr, "[%s] read: %s\n", role_name(role),
                    strerror(errno));
            return -1;
        }

        if (fds[0].revents & POLLNVAL) {
            fprintf(stderr, "[%s] недопустимый дескриптор в poll\n",
                    role_name(role));
            return -1;
        }
    }
}

static void print_usage(const char *program)
{
    fprintf(stderr,
            "Использование: %s r|w ПУТЬ_К_FIFO\n"
            "  r — читатель (FIFO -> stdout)\n"
            "  w — писатель (stdin -> FIFO)\n", program);
}

int main(int argc, char **argv)
{
    enum role role;
    const char *path;
    const char *who;
    struct fifo_info fifo;
    sigset_t block_mask;
    sigset_t old_mask;
    int signal_pipe[2] = {-1, -1};
    int fifo_fd = -1;
    int exit_status = EXIT_SUCCESS;
    size_t i;

    if (argc != 3) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    if (strcmp(argv[1], "r") == 0) {
        role = ROLE_READER;
    } else if (strcmp(argv[1], "w") == 0) {
        role = ROLE_WRITER;
    } else {
        fprintf(stderr, "Неизвестный режим «%s»\n", argv[1]);
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }
    path = argv[2];
    who = role_name(role);

    if (path[0] == '\0') {
        fprintf(stderr, "Путь к FIFO не может быть пустым\n");
        return EXIT_FAILURE;
    }

    if (make_signal_pipe(signal_pipe) == -1) {
        perror("pipe(сигнальный)");
        return EXIT_FAILURE;
    }

    /* На короткое время блокируем обрабатываемые сигналы, чтобы обработчик
     * не сработал до того, как будет известен write-конец self-pipe. */
    sigemptyset(&block_mask);
    for (i = 0; i < sizeof(k_handled_signals) / sizeof(k_handled_signals[0]); ++i) {
        sigaddset(&block_mask, k_handled_signals[i]);
    }
    if (sigprocmask(SIG_BLOCK, &block_mask, &old_mask) == -1) {
        perror("sigprocmask(SIG_BLOCK)");
        close_fd(&signal_pipe[0]);
        close_fd(&signal_pipe[1]);
        return EXIT_FAILURE;
    }

    g_signal_write_fd = signal_pipe[1];
    install_signal_handlers();

    if (sigprocmask(SIG_SETMASK, &old_mask, NULL) == -1) {
        perror("sigprocmask(SIG_SETMASK)");
        close_fd(&signal_pipe[0]);
        close_fd(&signal_pipe[1]);
        return EXIT_FAILURE;
    }

    if (ensure_fifo(path, &fifo) == -1) {
        /* ensure_fifo() мог создать FIFO и не суметь его проверить; в этом
         * случае created_here ещё false и удалять путь небезопасно. */
        close_fd(&signal_pipe[0]);
        close_fd(&signal_pipe[1]);
        return EXIT_FAILURE;
    }

    fprintf(stderr, "[%s] FIFO: %s%s\n", who, path,
            fifo.created_here ? " (создан этим процессом)" : " (уже существовал)");
    if (role == ROLE_READER) {
        fprintf(stderr, "[читатель] ожидаю открытия FIFO писателем...\n");
    } else {
        fprintf(stderr, "[писатель] ожидаю открытия FIFO читателем...\n");
    }
    fflush(stderr);

    fifo_fd = open_fifo(path, role, &fifo, signal_pipe[0]);
    if (fifo_fd == -1) {
        if (g_stop_signal != 0) {
            exit_status = 128 + (int)g_stop_signal;
        } else {
            exit_status = EXIT_FAILURE;
        }
        goto cleanup;
    }

    fprintf(stderr, "[%s] FIFO открыт\n", who);

    if (role == ROLE_READER) {
        if (pump_data(fifo_fd, STDOUT_FILENO, role, signal_pipe[0]) == -1) {
            exit_status = EXIT_FAILURE;
        }
    } else {
        if (pump_data(STDIN_FILENO, fifo_fd, role, signal_pipe[0]) == -1) {
            exit_status = EXIT_FAILURE;
        }
    }

    if (g_stop_signal != 0) {
        exit_status = 128 + (int)g_stop_signal;
    }

cleanup:
    /* Забираем сообщения о сигналах, которые прервали блокирующий вызов. */
    drain_signal_pipe(signal_pipe[0], who);

    close_fd(&fifo_fd);
    remove_owned_fifo(path, &fifo);
    close_fd(&signal_pipe[0]);
    close_fd(&signal_pipe[1]);

    return exit_status;
}
