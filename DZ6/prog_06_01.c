/*
 * prog_06_01.c
 *
 * Неименованные каналы (pipe) и безопасная обработка сигналов.
 *
 * Схема:
 *   родитель --(pipe to_child)--> дочерний процесс
 *   родитель <--(pipe from_child)-- дочерний процесс
 *
 * Родитель читает строку со stdin, отправляет её ребёнку, а ребёнок
 * переводит строку в верхний регистр и возвращает ответ. Родитель печатает
 * ответ. Оба процесса дополнительно имеют собственный неблокирующий
 * "сигнальный" pipe: обработчик сигнала пишет туда один байт с номером
 * сигнала. Основной цикл ждёт события через poll() и только в обычном
 * (не обработчике) контексте печатает сообщение.
 *
 * Ограничение: это учебная демонстрация. SIGKILL и SIGSTOP перехватить
 * невозможно; остальные сигналы обрабатываются только там, где это
 * предусмотрено программой (см. k_handled_signals).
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
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_LINE 4096U

/* Сигнальный обработчик не должен печатать, выделять память и т.п.
 * Он только записывает номер сигнала в pipe и (для завершающих сигналов)
 * выставляет sig_atomic_t-флаг, чтобы прервать блокирующий вызов. */
static volatile sig_atomic_t g_signal_write_fd = -1;
static volatile sig_atomic_t g_stop_signal = 0;

/* Сигналы, для которых программа пытается установить обработчик.
 * SIGKILL и SIGSTOP сюда принципиально не входят: их нельзя перехватить. */
static const int k_handled_signals[] = {
    SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2
};

enum line_result {
    LINE_OK = 0,
    LINE_EOF,
    LINE_STOP,
    LINE_ERROR,
    LINE_CHILD_EXIT
};

struct line_buffer {
    char data[MAX_LINE + 1U];
    size_t length;
    bool overflow;
};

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

/* Только async-signal-safe действия. */
static void signal_handler(int signo)
{
    int saved_errno = errno;
    unsigned char byte = (unsigned char)signo;
    int fd = (int)g_signal_write_fd;

    if (fd >= 0) {
        ssize_t written = write(fd, &byte, 1U);
        (void)written; /* Переполнение pipe допустимо: главный флаг не теряется. */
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
    /* Без SA_RESTART: прерванный poll()/read() должен вернуть EINTR, после
     * чего цикл проверит флаг завершения. */
    action.sa_flags = 0;

    for (i = 0; i < sizeof(k_handled_signals) / sizeof(k_handled_signals[0]); ++i) {
        int signo = k_handled_signals[i];

        if (sigaction(signo, &action, NULL) == -1) {
            /* Если система не разрешает установить обработчик, это не должно
             * ронять всю программу: сообщаем и продолжаем без него. */
            fprintf(stderr, "Предупреждение: не удалось установить обработчик %s: %s\n",
                    signal_name(signo), strerror(errno));
        }
    }

    /* При чтении/записи закрытого pipe хотим получить EPIPE и обработать
     * ошибку, а не быть убитыми сигналом SIGPIPE. */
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

/* Читает все накопившиеся события сигнального pipe. Вызывается только из
 * обычного контекста (не из обработчика). */
static void drain_signal_pipe(int fd, const char *role)
{
    for (;;) {
        unsigned char byte;
        ssize_t n = read(fd, &byte, 1U);

        if (n == 1) {
            int signo = (int)byte;
            fprintf(stderr, "[%s] получен %s (%d): %s\n", role,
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
                role, strerror(errno));
        return;
    }
}

static void line_buffer_reset(struct line_buffer *buffer)
{
    buffer->length = 0U;
    buffer->overflow = false;
    buffer->data[0] = '\0';
}

static void line_buffer_append(struct line_buffer *buffer, unsigned char ch)
{
    if (buffer->overflow) {
        return;
    }
    if (ch == '\0' || buffer->length >= MAX_LINE) {
        buffer->overflow = true;
        return;
    }
    buffer->data[buffer->length++] = (char)ch;
}

static void line_buffer_finish(struct line_buffer *buffer)
{
    if (buffer->length > 0U && buffer->data[buffer->length - 1U] == '\r') {
        --buffer->length;
    }
    buffer->data[buffer->length] = '\0';
}

static void line_buffer_copy(const struct line_buffer *buffer,
                             char *out, size_t out_size)
{
    size_t length = buffer->length;

    if (length >= out_size) {
        length = out_size - 1U;
    }
    memcpy(out, buffer->data, length);
    out[length] = '\0';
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

/* Отправляет строку вместе с ограничителем '\n'. */
static int send_line(int fd, const char *line, size_t length)
{
    char wire[MAX_LINE + 2U];

    if (length > MAX_LINE) {
        errno = EMSGSIZE;
        return -1;
    }
    memcpy(wire, line, length);
    wire[length] = '\n';
    return write_all(fd, wire, length + 1U);
}

/* Читает строку со stdin по одному байту. Это сознательно простое решение:
 * так poll() и обработка сигналов работают на каждом шаге, а stdio не
 * смешивается с poll() и не теряет уже прочитанные строки.
 *
 * Возвращает LINE_OK (строка готова, в том числе неполная строка перед EOF;
 * then *eof == true), LINE_EOF (EOF без данных), LINE_STOP или LINE_ERROR. */
static enum line_result read_stdin_line(char *out, size_t out_size,
                                        size_t *out_length, bool *eof,
                                        int signal_read_fd, int child_read_fd)
{
    struct line_buffer buffer;
    struct pollfd fds[3];

    line_buffer_reset(&buffer);
    *eof = false;

    for (;;) {
        if (g_stop_signal != 0) {
            return LINE_STOP;
        }

        fds[0].fd = STDIN_FILENO;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = signal_read_fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;
        /* События не запрашиваем: нужен только POLLHUP/POLLERR, который
         * poll сообщает всегда. Так родитель замечает смерть ребёнка, пока
         * ждёт ввода, и сразу вызывает waitpid(). */
        fds[2].fd = child_read_fd;
        fds[2].events = 0;
        fds[2].revents = 0;

        int ready = poll(fds, 3, -1);
        if (ready == -1) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[родитель] poll(stdin): %s\n", strerror(errno));
            return LINE_ERROR;
        }

        if (fds[1].revents & POLLIN) {
            drain_signal_pipe(signal_read_fd, "родитель");
            if (g_stop_signal != 0) {
                return LINE_STOP;
            }
        }

        if (fds[2].revents & (POLLHUP | POLLERR)) {
            fprintf(stderr,
                    "[родитель] дочерний процесс завершился, пока ожидался ввод\n");
            return LINE_CHILD_EXIT;
        }

        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char ch;
            ssize_t n = read(STDIN_FILENO, &ch, 1U);

            if (n == 1) {
                if (ch == '\n') {
                    line_buffer_finish(&buffer);
                    if (buffer.overflow) {
                        fprintf(stderr,
                                "[родитель] строка длиннее %u байт — пропущена\n",
                                (unsigned)MAX_LINE);
                        line_buffer_reset(&buffer);
                        continue;
                    }
                    *out_length = buffer.length;
                    line_buffer_copy(&buffer, out, out_size);
                    return LINE_OK;
                }
                line_buffer_append(&buffer, ch);
                continue;
            }

            if (n == 0) {
                *eof = true;
                if (buffer.overflow) {
                    fprintf(stderr,
                            "[родитель] строка длиннее %u байт — пропущена\n",
                            (unsigned)MAX_LINE);
                    return LINE_EOF;
                }
                if (buffer.length == 0U) {
                    return LINE_EOF;
                }
                /* В каноническом режиме Ctrl+D после набранных символов
                 * отдаёт их без перевода строки; не теряем такой хвост. */
                line_buffer_finish(&buffer);
                *out_length = buffer.length;
                line_buffer_copy(&buffer, out, out_size);
                return LINE_OK;
            }

            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[родитель] read(stdin): %s\n", strerror(errno));
            return LINE_ERROR;
        }
    }
}

/* Читает одну строку-ответ от дочернего процесса. */
static enum line_result read_child_line(int child_fd, int signal_read_fd,
                                        char *out, size_t out_size)
{
    struct line_buffer buffer;
    struct pollfd fds[2];

    line_buffer_reset(&buffer);

    for (;;) {
        if (g_stop_signal != 0) {
            return LINE_STOP;
        }

        fds[0].fd = child_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = signal_read_fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int ready = poll(fds, 2, -1);
        if (ready == -1) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[родитель] poll(ответ ребёнка): %s\n", strerror(errno));
            return LINE_ERROR;
        }

        if (fds[1].revents & POLLIN) {
            drain_signal_pipe(signal_read_fd, "родитель");
            if (g_stop_signal != 0) {
                return LINE_STOP;
            }
        }

        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char ch;
            ssize_t n = read(child_fd, &ch, 1U);

            if (n == 1) {
                if (ch == '\n') {
                    line_buffer_finish(&buffer);
                    if (buffer.overflow) {
                        fprintf(stderr,
                                "[родитель] ответ длиннее %u байт\n",
                                (unsigned)MAX_LINE);
                        return LINE_ERROR;
                    }
                    line_buffer_copy(&buffer, out, out_size);
                    return LINE_OK;
                }
                line_buffer_append(&buffer, ch);
                continue;
            }

            if (n == 0) {
                if (buffer.length > 0U) {
                    fprintf(stderr,
                            "[родитель] ребёнок закрыл канал посреди ответа\n");
                }
                return LINE_EOF;
            }

            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[родитель] read(ответ ребёнка): %s\n", strerror(errno));
            return LINE_ERROR;
        }
    }
}

/* Переводит ASCII-буквы в верхний регистр. Локаль не используется, чтобы
 * поведение было одинаковым независимо от окружения. */
static void uppercase_ascii(char *line)
{
    char *p = line;

    while (*p != '\0') {
        if (*p >= 'a' && *p <= 'z') {
            *p = (char)(*p - 'a' + 'A');
        }
        ++p;
    }
}

static int send_upper_line(int response_fd, char *line)
{
    uppercase_ascii(line);
    return send_line(response_fd, line, strlen(line));
}

/* Код дочернего процесса. Сюда попадаем после fork(), поэтому все выходы —
 * через _exit(): нельзя повторно сбрасывать буферы stdio родителя. */
static int child_main(int request_fd, int response_fd,
                      int inherited_signal_read_fd,
                      int inherited_signal_write_fd,
                      sigset_t old_mask)
{
    int child_signal[2] = {-1, -1};
    struct line_buffer buffer;
    int status = EXIT_SUCCESS;

    /* Ребёнку не нужен сигнальный pipe родителя. */
    close_fd(&inherited_signal_read_fd);
    close_fd(&inherited_signal_write_fd);
    g_signal_write_fd = -1;

    /* Ребёнок не читает терминал; закрываем лишний дескриптор. */
    close(STDIN_FILENO);

    if (make_signal_pipe(child_signal) == -1) {
        fprintf(stderr, "[ребёнок] не удалось создать сигнальный pipe: %s\n",
                strerror(errno));
        close(request_fd);
        close(response_fd);
        return EXIT_FAILURE;
    }

    g_signal_write_fd = child_signal[1];
    install_signal_handlers();

    if (sigprocmask(SIG_SETMASK, &old_mask, NULL) == -1) {
        fprintf(stderr, "[ребёнок] sigprocmask: %s\n", strerror(errno));
        close_fd(&child_signal[0]);
        close_fd(&child_signal[1]);
        close(request_fd);
        close(response_fd);
        return EXIT_FAILURE;
    }

    line_buffer_reset(&buffer);

    for (;;) {
        struct pollfd fds[2];
        int ready;

        if (g_stop_signal != 0) {
            status = 128 + (int)g_stop_signal;
            break;
        }

        fds[0].fd = request_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = child_signal[0];
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        ready = poll(fds, 2, -1);
        if (ready == -1) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[ребёнок] poll: %s\n", strerror(errno));
            status = EXIT_FAILURE;
            break;
        }

        if (fds[1].revents & POLLIN) {
            drain_signal_pipe(child_signal[0], "ребёнок");
            if (g_stop_signal != 0) {
                status = 128 + (int)g_stop_signal;
                break;
            }
        }

        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char ch;
            ssize_t n = read(request_fd, &ch, 1U);

            if (n == 1) {
                if (ch == '\n') {
                    line_buffer_finish(&buffer);
                    if (buffer.overflow) {
                        fprintf(stderr,
                                "[ребёнок] строка длиннее %u байт — пропущена\n",
                                (unsigned)MAX_LINE);
                        line_buffer_reset(&buffer);
                        continue;
                    }
                    if (send_upper_line(response_fd, buffer.data) == -1) {
                        fprintf(stderr, "[ребёнок] write(ответ): %s\n",
                                strerror(errno));
                        status = EXIT_FAILURE;
                        break;
                    }
                    line_buffer_reset(&buffer);
                    continue;
                }
                line_buffer_append(&buffer, ch);
                continue;
            }

            if (n == 0) {
                /* Родитель закрыл свой конец канала. Если остался хвост без
                 * '\n', всё равно обработаем его и завершимся. */
                if (buffer.overflow) {
                    fprintf(stderr,
                            "[ребёнок] строка длиннее %u байт — пропущена\n",
                            (unsigned)MAX_LINE);
                } else if (buffer.length > 0U) {
                    line_buffer_finish(&buffer);
                    if (send_upper_line(response_fd, buffer.data) == -1) {
                        fprintf(stderr, "[ребёнок] write(ответ): %s\n",
                                strerror(errno));
                        status = EXIT_FAILURE;
                        break;
                    }
                }
                break;
            }

            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[ребёнок] read(запрос): %s\n", strerror(errno));
            status = EXIT_FAILURE;
            break;
        }
    }

    /* Если завершающий сигнал прервал блокирующий вызов и цикл вышел до
     * poll(), всё равно забираем сообщение из self-pipe и печатаем его. */
    drain_signal_pipe(child_signal[0], "ребёнок");

    close_fd(&child_signal[0]);
    close_fd(&child_signal[1]);
    close(request_fd);
    close(response_fd);
    return status;
}

/* Завершает дочерний процесс и обязательно пожинает его, чтобы не оставить
 * зомби. При need_terminate посылает SIGTERM (обрабатывается ребёнком). */
static void reap_child(pid_t child, bool need_terminate, int *child_status)
{
    int saved_errno = 0;

    if (need_terminate) {
        if (kill(child, SIGTERM) == -1 && errno != ESRCH) {
            fprintf(stderr, "[родитель] kill(SIGTERM) ребёнку: %s\n",
                    strerror(errno));
        }
    }

    for (;;) {
        pid_t result = waitpid(child, child_status, 0);

        if (result == child) {
            break;
        }
        if (result == -1 && errno == EINTR) {
            continue;
        }
        saved_errno = errno;
        break;
    }

    if (saved_errno != 0) {
        fprintf(stderr, "[родитель] waitpid: %s\n", strerror(saved_errno));
    }
}

int main(void)
{
    int to_child[2] = {-1, -1};
    int from_child[2] = {-1, -1};
    int signal_pipe[2] = {-1, -1};
    sigset_t block_mask;
    sigset_t old_mask;
    sigset_t *old_mask_ptr = &old_mask;
    pid_t child = -1;
    pid_t created_child;
    size_t i;
    bool masks_saved = false;
    bool child_reaped = false;
    bool terminate_child = false;
    int child_status = 0;
    int exit_status = EXIT_SUCCESS;

    if (pipe(to_child) == -1) {
        perror("pipe(to_child)");
        return EXIT_FAILURE;
    }
    if (pipe(from_child) == -1) {
        perror("pipe(from_child)");
        close_fd(&to_child[0]);
        close_fd(&to_child[1]);
        return EXIT_FAILURE;
    }
    if (make_signal_pipe(signal_pipe) == -1) {
        perror("pipe(сигнальный)");
        close_fd(&to_child[0]);
        close_fd(&to_child[1]);
        close_fd(&from_child[0]);
        close_fd(&from_child[1]);
        return EXIT_FAILURE;
    }

    /* Блокируем обрабатываемые сигналы на время fork() и настройки
     * сигнальных pipe в обоих процессах. */
    sigemptyset(&block_mask);
    for (i = 0; i < sizeof(k_handled_signals) / sizeof(k_handled_signals[0]); ++i) {
        sigaddset(&block_mask, k_handled_signals[i]);
    }
    if (sigprocmask(SIG_BLOCK, &block_mask, &old_mask) == -1) {
        perror("sigprocmask(SIG_BLOCK)");
        close_fd(&to_child[0]);
        close_fd(&to_child[1]);
        close_fd(&from_child[0]);
        close_fd(&from_child[1]);
        close_fd(&signal_pipe[0]);
        close_fd(&signal_pipe[1]);
        return EXIT_FAILURE;
    }
    masks_saved = true;

    g_signal_write_fd = signal_pipe[1];
    install_signal_handlers();

    created_child = fork();
    if (created_child == -1) {
        perror("fork");
        close_fd(&to_child[0]);
        close_fd(&to_child[1]);
        close_fd(&from_child[0]);
        close_fd(&from_child[1]);
        close_fd(&signal_pipe[0]);
        close_fd(&signal_pipe[1]);
        (void)sigprocmask(SIG_SETMASK, old_mask_ptr, NULL);
        return EXIT_FAILURE;
    }

    if (created_child == 0) {
        /* Ребёнок: закрываем концы, которые ему не принадлежат. */
        close_fd(&to_child[1]);
        close_fd(&from_child[0]);
        _exit(child_main(to_child[0], from_child[1],
                         signal_pipe[0], signal_pipe[1], old_mask));
    }

    child = created_child;

    /* Родитель: закрываем ненужные ему концы каналов. */
    close_fd(&to_child[0]);
    close_fd(&from_child[1]);

    if (sigprocmask(SIG_SETMASK, old_mask_ptr, NULL) == -1) {
        fprintf(stderr, "sigprocmask(SIG_SETMASK): %s\n", strerror(errno));
        exit_status = EXIT_FAILURE;
        terminate_child = true;
        goto cleanup;
    }

    fprintf(stdout,
            "Родитель: PID %ld, дочерний процесс: PID %ld. "
            "Вводите строки (Ctrl+D — выход).\n",
            (long)getpid(), (long)child);
    fflush(stdout);

    for (;;) {
        char line[MAX_LINE + 1U];
        size_t line_length = 0U;
        bool eof = false;
        enum line_result result;

        if (g_stop_signal != 0) {
            break;
        }

        fprintf(stdout, "> ");
        fflush(stdout);

        result = read_stdin_line(line, sizeof(line), &line_length, &eof,
                                 signal_pipe[0], from_child[0]);
        if (result == LINE_STOP) {
            exit_status = 128 + (int)g_stop_signal;
            break;
        }
        if (result == LINE_CHILD_EXIT) {
            exit_status = EXIT_FAILURE;
            break;
        }
        if (result == LINE_ERROR) {
            exit_status = EXIT_FAILURE;
            terminate_child = true;
            break;
        }
        if (result == LINE_EOF) {
            /* Пустой Ctrl+D: закрываем вход ребёнка и ждём его завершения. */
            close_fd(&to_child[1]);
            break;
        }

        /* Пустую строку не пересылаем: задания на неё нет. */
        if (line_length == 0U) {
            if (eof) {
                close_fd(&to_child[1]);
                break;
            }
            continue;
        }

        if (send_line(to_child[1], line, line_length) == -1) {
            if (errno == EPIPE) {
                fprintf(stderr,
                        "[родитель] ребёнок закрыл входной канал (EPIPE)\n");
            } else {
                fprintf(stderr, "[родитель] write(ребёнку): %s\n",
                        strerror(errno));
            }
            exit_status = EXIT_FAILURE;
            terminate_child = true;
            break;
        }

        if (eof) {
            /* Последняя строка была без '\n'. Закрываем вход, чтобы ребёнок
             * после ответа увидел EOF. */
            close_fd(&to_child[1]);
        }

        {
            char reply[MAX_LINE + 1U];
            enum line_result reply_result = read_child_line(from_child[0],
                                                            signal_pipe[0],
                                                            reply, sizeof(reply));

            if (reply_result == LINE_STOP) {
                exit_status = 128 + (int)g_stop_signal;
                break;
            }
            if (reply_result == LINE_EOF) {
                fprintf(stderr,
                        "[родитель] канал от ребёнка закрыт до получения ответа\n");
                exit_status = EXIT_FAILURE;
                break;
            }
            if (reply_result == LINE_ERROR) {
                exit_status = EXIT_FAILURE;
                terminate_child = true;
                break;
            }

            fprintf(stdout, "[родитель] ответ: %s\n", reply);
            fflush(stdout);
        }

        if (eof) {
            close_fd(&to_child[1]);
            break;
        }
    }

    if (g_stop_signal != 0 && exit_status == EXIT_SUCCESS) {
        exit_status = 128 + (int)g_stop_signal;
    }

cleanup:
    /* Если завершающий сигнал прервал блокирующий вызов, событие могло
     * остаться в self-pipe: печатаем его до выхода. */
    drain_signal_pipe(signal_pipe[0], "родитель");

    /* Закрываем каналы. Для штатного EOF ребёнок сам увидит конец входа;
     * при ошибке/сигнале дополнительно просим его завершиться. */
    close_fd(&to_child[1]);
    close_fd(&from_child[0]);
    if (child > 0 && !child_reaped) {
        if (g_stop_signal != 0 || exit_status != EXIT_SUCCESS) {
            terminate_child = true;
        }
        reap_child(child, terminate_child, &child_status);
        child_reaped = true;
    }

    close_fd(&signal_pipe[0]);
    close_fd(&signal_pipe[1]);
    close_fd(&to_child[0]);
    close_fd(&from_child[1]);

    if (masks_saved) {
        (void)sigprocmask(SIG_SETMASK, old_mask_ptr, NULL);
    }

    return exit_status;
}
