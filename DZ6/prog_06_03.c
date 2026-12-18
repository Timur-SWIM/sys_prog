/*
 * prog_06_03.c
 *
 * Зашифрованный P2P-чат: TCP, UDP или ICMP.
 *
 * Центрального сервера приложения нет. Для TCP один экземпляр слушает (-L),
 * второй подключается (-H -P). Для UDP оба экземпляра привязываются к своим
 * локальным портам (-L) и отправляют датаграммы на адрес/порт партнёра
 * (-H -P). Для ICMP используется raw socket и ICMP Echo Request; адрес
 * партнёра задаётся через -H, портов у ICMP нет.
 *
 * Шифрование:
 *   - пароль вводится с терминала без эха и не передаётся по сети;
 *   - ключ выводится через PBKDF2-HMAC-SHA256 (600 000 итераций);
 *   - у каждого экземпляра случайная 16-байтовая соль на сессию, она входит
 *     в каждый кадр; партнёр выводит из неё свой ключ проверки;
 *   - каждый кадр шифруется AES-256-GCM со случайным 12-байтовым nonce;
 *   - заголовок кадра (магия, версия, соль, nonce, длина) передаётся как
 *     AAD и защищён тегом GCM;
 *   - при неверном пароле/изменении кадра тег не совпадает, кадр
 *     отбрасывается, в терминал выводится сообщение об ошибке.
 *
 * Формат кадра (все многобайтовые числа — big-endian):
 *   0..3   магия "SP6C"
 *   4      версия (1)
 *   5..20  соль (16)
 *   21..32 nonce (12)
 *   33..34 длина шифротекста (2)
 *   35..50 тег GCM (16)
 *   51..   шифротекст
 * Для TCP длина в заголовке служит кадрированием потока; приёмник
 * накапливает байты и обрабатывает только целые кадры (частичные recv()).
 *
 * Сигналы обрабатываются через self-pipe: обработчик только пишет номер
 * сигнала, основной цикл poll() печатает сообщения. SIGKILL и SIGSTOP
 * перехватить невозможно; программа обрабатывает INT/TERM/HUP/QUIT/USR1/USR2,
 * а SIGPIPE игнорирует и обрабатывает EPIPE как ошибку записи.
 */

#define _GNU_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#define MAX_MESSAGE 1024U
#define PASSWORD_MAX 256U
#define SALT_LEN 16U
#define NONCE_LEN 12U
#define TAG_LEN 16U
#define KEY_LEN 32U
#define PBKDF2_ITERATIONS 600000
#define FRAME_MAGIC "SP6C"
#define FRAME_MAGIC_LEN 4U
#define FRAME_VERSION 1U

#define OFF_MAGIC 0U
#define OFF_VERSION 4U
#define OFF_SALT 5U
#define OFF_NONCE 21U
#define OFF_LENGTH 33U
#define OFF_TAG 35U
#define AAD_SIZE 35U
#define HEADER_SIZE 51U
#define FRAME_MAX (HEADER_SIZE + MAX_MESSAGE)
#define ICMP_HEADER_LEN 8U

static volatile sig_atomic_t g_signal_write_fd = -1;
static volatile sig_atomic_t g_stop_signal = 0;

static const int k_handled_signals[] = {
    SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2
};

enum transport {
    TRANSPORT_TCP,
    TRANSPORT_UDP,
    TRANSPORT_ICMP
};

enum decrypt_result {
    DECRYPT_OK = 0,
    DECRYPT_AUTH_FAILED = 1,
    DECRYPT_ERROR = -1
};

struct options {
    bool transport_set;
    enum transport transport;
    bool local_port_set;
    bool peer_set;
    bool peer_port_set;
    uint16_t local_port;
    uint16_t peer_port;
    struct in_addr peer_addr;
};

struct crypto_ctx {
    unsigned char password[PASSWORD_MAX];
    size_t password_len;
    unsigned char local_salt[SALT_LEN];
    unsigned char local_key[KEY_LEN];
    bool have_peer_key;
    unsigned char peer_salt[SALT_LEN];
    unsigned char peer_key[KEY_LEN];
};

struct chat_session {
    enum transport transport;
    int fd;
    struct sockaddr_in peer;
    bool tcp_listener;
    uint16_t icmp_echo_id;
    uint16_t icmp_echo_seq;
    struct crypto_ctx crypto;
    unsigned char tcp_buffer[FRAME_MAX];
    size_t tcp_buffer_len;
    unsigned char input_line[MAX_MESSAGE + 1U];
    size_t input_line_len;
    bool input_overflow;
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

/* Только async-signal-safe операции. */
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
    action.sa_flags = 0; /* без SA_RESTART: poll/read должны просыпаться */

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

/* Печатает события self-pipe. Только обычный контекст! */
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

static void secure_zero(void *data, size_t length)
{
    volatile unsigned char *p = data;

    while (length > 0U) {
        *p++ = 0U;
        --length;
    }
}

static const char *transport_name(enum transport transport)
{
    switch (transport) {
    case TRANSPORT_TCP:  return "tcp";
    case TRANSPORT_UDP:  return "udp";
    case TRANSPORT_ICMP: return "icmp";
    default:             return "?";
    }
}

static void print_help(FILE *stream, const char *program)
{
    fprintf(stream,
            "Зашифрованный P2P-чат (TCP/UDP/ICMP)\n"
            "\n"
            "Использование:\n"
            "  %s -m tcp -L ПОРТ\n"
            "  %s -m tcp -H IPv4 -P ПОРТ\n"
            "  %s -m udp -L ЛОКАЛЬНЫЙ_ПОРТ -H IPv4 -P ПОРТ_ПАРТНЁРА\n"
            "  %s -m icmp -H IPv4\n"
            "\n"
            "Параметры:\n"
            "  -m tcp|udp|icmp  транспорт (обязательно)\n"
            "  -L ПОРТ          локальный порт: TCP-слушатель или UDP-приёмник\n"
            "  -H IPv4          IPv4-адрес партнёра\n"
            "  -P ПОРТ          порт партнёра\n"
            "  -h               эта справка\n"
            "\n"
            "Пароль запрашивается отдельно у каждого участника и в аргументах\n"
            "командной строки не задаётся. Ввод пароля не отображается.\n"
            "Для ICMP нужны root или capability CAP_NET_RAW; запускать весь\n"
            "процесс от root необязательно. Пример настройки capability:\n"
            "  sudo setcap cap_net_raw+ep %s\n"
            "\n"
            "Управление в чате: /quit — выход; Ctrl+D, SIGINT, SIGTERM — завершение.\n",
            program, program, program, program, program);
}

static int parse_port(const char *text, uint16_t *port)
{
    char *end = NULL;
    long value;

    if (text == NULL || text[0] == '\0') {
        return -1;
    }

    errno = 0;
    value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 1L || value > 65535L) {
        return -1;
    }
    *port = (uint16_t)value;
    return 0;
}

static bool tcp_is_listener(const struct options *options)
{
    return options->transport == TRANSPORT_TCP && options->local_port_set;
}

enum parse_result {
    PARSE_OK,
    PARSE_HELP,
    PARSE_ERROR
};

static enum parse_result parse_options(int argc, char **argv,
                                       struct options *options)
{
    int opt;

    memset(options, 0, sizeof(*options));
    opterr = 0;

    while ((opt = getopt(argc, argv, "m:L:H:P:h")) != -1) {
        switch (opt) {
        case 'm':
            if (strcmp(optarg, "tcp") == 0) {
                options->transport = TRANSPORT_TCP;
            } else if (strcmp(optarg, "udp") == 0) {
                options->transport = TRANSPORT_UDP;
            } else if (strcmp(optarg, "icmp") == 0) {
                options->transport = TRANSPORT_ICMP;
            } else {
                fprintf(stderr, "Неизвестный транспорт «%s» (нужен tcp, udp или icmp)\n",
                        optarg);
                return PARSE_ERROR;
            }
            options->transport_set = true;
            break;

        case 'L':
            if (parse_port(optarg, &options->local_port) == -1) {
                fprintf(stderr, "Некорректный локальный порт «%s»\n", optarg);
                return PARSE_ERROR;
            }
            options->local_port_set = true;
            break;

        case 'P':
            if (parse_port(optarg, &options->peer_port) == -1) {
                fprintf(stderr, "Некорректный порт партнёра «%s»\n", optarg);
                return PARSE_ERROR;
            }
            options->peer_port_set = true;
            break;

        case 'H':
            if (inet_pton(AF_INET, optarg, &options->peer_addr) != 1) {
                fprintf(stderr, "Некорректный IPv4-адрес «%s» (пример: 127.0.0.1)\n",
                        optarg);
                return PARSE_ERROR;
            }
            options->peer_set = true;
            break;

        case 'h':
            print_help(stdout, argv[0]);
            return PARSE_HELP;

        case '?':
        default:
            fprintf(stderr, "Неизвестный или неполный параметр командной строки\n");
            return PARSE_ERROR;
        }
    }

    if (optind != argc) {
        fprintf(stderr, "Лишний аргумент «%s»\n", argv[optind]);
        return PARSE_ERROR;
    }

    if (!options->transport_set) {
        fprintf(stderr, "Не указан транспорт: используйте -m tcp, -m udp или -m icmp\n");
        return PARSE_ERROR;
    }

    if (options->transport == TRANSPORT_TCP) {
        if (tcp_is_listener(options)) {
            if (options->peer_set || options->peer_port_set) {
                fprintf(stderr,
                        "Для TCP-слушателя задавайте только -L; -H и -P не нужны\n");
                return PARSE_ERROR;
            }
        } else if (!options->local_port_set && options->peer_set &&
                   options->peer_port_set) {
            /* TCP-клиент: -H и -P, без -L. */
        } else {
            fprintf(stderr,
                    "TCP: укажите либо -L ПОРТ (слушатель), либо -H IPv4 -P ПОРТ "
                    "(клиент)\n");
            return PARSE_ERROR;
        }
    } else if (options->transport == TRANSPORT_UDP) {
        if (!options->local_port_set || !options->peer_set ||
            !options->peer_port_set) {
            fprintf(stderr,
                    "UDP: нужны -L ЛОКАЛЬНЫЙ_ПОРТ, -H IPv4 и -P ПОРТ_ПАРТНЁРА\n");
            return PARSE_ERROR;
        }
    } else {
        if (!options->peer_set || options->local_port_set ||
            options->peer_port_set) {
            fprintf(stderr, "ICMP: нужен только -H IPv4 (без -L и -P)\n");
            return PARSE_ERROR;
        }
    }

    return PARSE_OK;
}

/* ---------- Пароль и терминал ---------- */

/* Читает пароль без эха. Возвращает 0 при успехе. При не-tty (например,
 * перенаправленном stdin) echo и так не выводится, а ввод читается построчно.
 * Пароль не печатается и не попадает в argv. */
static int read_password(unsigned char *out, size_t out_size, size_t *out_len)
{
    struct termios saved;
    struct termios no_echo;
    bool tty = isatty(STDIN_FILENO) == 1;
    bool echo_changed = false;
    bool overflow = false;
    bool read_error = false;
    bool at_eof = false;
    size_t length = 0U;

    if (out_size == 0U) {
        errno = EINVAL;
        return -1;
    }

    if (tty) {
        if (tcgetattr(STDIN_FILENO, &saved) == -1) {
            perror("tcgetattr");
            return -1;
        }
        no_echo = saved;
        no_echo.c_lflag &= (tcflag_t)~(ECHO | ECHONL);
        if (tcsetattr(STDIN_FILENO, TCSANOW, &no_echo) == -1) {
            perror("tcsetattr (отключение эха)");
            return -1;
        }
        echo_changed = true;
    }

    fprintf(stderr, "Пароль (ввод не отображается): ");
    fflush(stderr);

    for (;;) {
        unsigned char ch;
        ssize_t n;

        if (g_stop_signal != 0) {
            break;
        }

        n = read(STDIN_FILENO, &ch, 1U);
        if (n == 1) {
            if (ch == '\n') {
                break;
            }
            if (ch == '\0') {
                overflow = true;
                continue;
            }
            if (overflow) {
                continue;
            }
            if (length + 1U >= out_size) {
                overflow = true;
                continue;
            }
            out[length++] = ch;
            continue;
        }
        if (n == 0) {
            at_eof = true;
            break;
        }
        if (errno == EINTR) {
            if (g_stop_signal != 0) {
                break;
            }
            continue;
        }
        perror("read(пароль)");
        read_error = true;
        break;
    }

    if (echo_changed) {
        if (tcsetattr(STDIN_FILENO, TCSANOW, &saved) == -1) {
            fprintf(stderr, "Не удалось восстановить режим терминала: %s\n",
                    strerror(errno));
            read_error = true;
        }
        fprintf(stderr, "\n");
        fflush(stderr);
    }

    if (read_error || g_stop_signal != 0) {
        secure_zero(out, out_size);
        return -1;
    }
    if (overflow) {
        fprintf(stderr, "Пароль слишком длинный (максимум %u байт)\n",
                (unsigned)(out_size - 1U));
        secure_zero(out, out_size);
        return -1;
    }
    if (length > 0U && out[length - 1U] == '\r') {
        --length;
    }
    if (length == 0U) {
        fprintf(stderr, "Пароль не может быть пустым%s\n",
                at_eof ? " (EOF)" : "");
        secure_zero(out, out_size);
        return -1;
    }

    out[length] = '\0';
    *out_len = length;
    return 0;
}

/* ---------- Криптография ---------- */

static void log_openssl_error(const char *context)
{
    unsigned long code = ERR_get_error();
    char buffer[256];

    if (code == 0UL) {
        fprintf(stderr, "%s\n", context);
        return;
    }
    ERR_error_string_n(code, buffer, sizeof(buffer));
    fprintf(stderr, "%s: %s\n", context, buffer);
}

static int derive_key(const unsigned char *password, size_t password_len,
                      const unsigned char salt[SALT_LEN],
                      unsigned char key[KEY_LEN])
{
    if (PKCS5_PBKDF2_HMAC((const char *)password, (int)password_len,
                          salt, (int)SALT_LEN, PBKDF2_ITERATIONS,
                          EVP_sha256(), (int)KEY_LEN, key) != 1) {
        log_openssl_error("PBKDF2-HMAC-SHA256");
        return -1;
    }
    return 0;
}

static int crypto_prepare(struct crypto_ctx *ctx)
{
    ERR_clear_error();

    if (RAND_bytes(ctx->local_salt, (int)SALT_LEN) != 1) {
        log_openssl_error("RAND_bytes(соль)");
        return -1;
    }
    if (derive_key(ctx->password, ctx->password_len, ctx->local_salt,
                   ctx->local_key) == -1) {
        return -1;
    }
    ctx->have_peer_key = false;
    return 0;
}

static void crypto_destroy(struct crypto_ctx *ctx)
{
    secure_zero(ctx->password, sizeof(ctx->password));
    secure_zero(ctx->local_salt, sizeof(ctx->local_salt));
    secure_zero(ctx->local_key, sizeof(ctx->local_key));
    secure_zero(ctx->peer_salt, sizeof(ctx->peer_salt));
    secure_zero(ctx->peer_key, sizeof(ctx->peer_key));
    ctx->password_len = 0U;
    ctx->have_peer_key = false;
}

/* Разбирает заголовок кадра. Возвращает 1, если кадр целиком доступен;
 * 0, если данных пока мало (для TCP); -1 при некорректном заголовке. */
static int frame_parse(const unsigned char *buffer, size_t available,
                       size_t *total_out, uint16_t *ciphertext_len_out)
{
    uint16_t ciphertext_len;
    size_t total;

    if (available < HEADER_SIZE) {
        return 0;
    }
    if (memcmp(buffer + OFF_MAGIC, FRAME_MAGIC, FRAME_MAGIC_LEN) != 0 ||
        buffer[OFF_VERSION] != FRAME_VERSION) {
        return -1;
    }

    ciphertext_len = (uint16_t)(((uint16_t)buffer[OFF_LENGTH] << 8) |
                                (uint16_t)buffer[OFF_LENGTH + 1U]);
    if (ciphertext_len == 0U || ciphertext_len > MAX_MESSAGE) {
        return -1;
    }

    total = (size_t)HEADER_SIZE + (size_t)ciphertext_len;
    if (available < total) {
        return 0;
    }

    if (total_out != NULL) {
        *total_out = total;
    }
    if (ciphertext_len_out != NULL) {
        *ciphertext_len_out = ciphertext_len;
    }
    return 1;
}

/* Шифрует сообщение и собирает полный кадр. */
static int crypto_encrypt(struct crypto_ctx *ctx,
                          const unsigned char *plaintext, size_t plaintext_len,
                          unsigned char *frame, size_t *frame_len)
{
    EVP_CIPHER_CTX *evp = NULL;
    uint16_t network_len;
    int written = 0;
    int produced = 0;
    int ok = -1;

    if (plaintext_len == 0U || plaintext_len > MAX_MESSAGE) {
        errno = EINVAL;
        return -1;
    }

    ERR_clear_error();
    memset(frame, 0, HEADER_SIZE);
    memcpy(frame + OFF_MAGIC, FRAME_MAGIC, FRAME_MAGIC_LEN);
    frame[OFF_VERSION] = FRAME_VERSION;
    memcpy(frame + OFF_SALT, ctx->local_salt, SALT_LEN);

    if (RAND_bytes(frame + OFF_NONCE, (int)NONCE_LEN) != 1) {
        log_openssl_error("RAND_bytes(nonce)");
        return -1;
    }

    network_len = htons((uint16_t)plaintext_len);
    memcpy(frame + OFF_LENGTH, &network_len, sizeof(network_len));

    evp = EVP_CIPHER_CTX_new();
    if (evp == NULL) {
        log_openssl_error("EVP_CIPHER_CTX_new");
        return -1;
    }

    if (EVP_EncryptInit_ex(evp, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1 ||
        EVP_CIPHER_CTX_ctrl(evp, EVP_CTRL_GCM_SET_IVLEN, (int)NONCE_LEN,
                            NULL) != 1 ||
        EVP_EncryptInit_ex(evp, NULL, NULL, ctx->local_key,
                           frame + OFF_NONCE) != 1) {
        goto done;
    }

    /* Заголовок (без тега) аутентифицируется как AAD. */
    if (EVP_EncryptUpdate(evp, NULL, &produced, frame, (int)AAD_SIZE) != 1) {
        goto done;
    }
    if (EVP_EncryptUpdate(evp, frame + HEADER_SIZE, &produced,
                          plaintext, (int)plaintext_len) != 1) {
        goto done;
    }
    written = produced;
    if (EVP_EncryptFinal_ex(evp, frame + HEADER_SIZE + written, &produced) != 1) {
        goto done;
    }
    written += produced;
    if (written != (int)plaintext_len) {
        goto done;
    }
    if (EVP_CIPHER_CTX_ctrl(evp, EVP_CTRL_GCM_GET_TAG, (int)TAG_LEN,
                            frame + OFF_TAG) != 1) {
        goto done;
    }

    *frame_len = (size_t)HEADER_SIZE + plaintext_len;
    ok = 0;

done:
    if (ok != 0) {
        log_openssl_error("Ошибка AES-256-GCM при шифровании");
    }
    EVP_CIPHER_CTX_free(evp);
    return ok;
}

/* Расшифровывает полный кадр. DECRYPT_AUTH_FAILED означает неверный пароль
 * или изменённый кадр; DECRYPT_ERROR — внутреннюю ошибку/неверный формат. */
static enum decrypt_result crypto_decrypt(struct crypto_ctx *ctx,
                                          const unsigned char *frame,
                                          size_t frame_len,
                                          unsigned char *plaintext,
                                          size_t *plaintext_len)
{
    EVP_CIPHER_CTX *evp = NULL;
    unsigned char candidate_key[KEY_LEN];
    const unsigned char *key;
    bool candidate = false;
    size_t total = 0U;
    uint16_t ciphertext_len = 0U;
    int written = 0;
    int produced = 0;
    enum decrypt_result result = DECRYPT_ERROR;

    memset(candidate_key, 0, sizeof(candidate_key));
    ERR_clear_error();

    if (frame_parse(frame, frame_len, &total, &ciphertext_len) != 1 ||
        total != frame_len) {
        return DECRYPT_ERROR;
    }

    if (ctx->have_peer_key &&
        memcmp(frame + OFF_SALT, ctx->peer_salt, SALT_LEN) == 0) {
        key = ctx->peer_key;
    } else {
        if (derive_key(ctx->password, ctx->password_len, frame + OFF_SALT,
                       candidate_key) == -1) {
            return DECRYPT_ERROR;
        }
        key = candidate_key;
        candidate = true;
    }

    evp = EVP_CIPHER_CTX_new();
    if (evp == NULL) {
        log_openssl_error("EVP_CIPHER_CTX_new");
        goto done;
    }

    if (EVP_DecryptInit_ex(evp, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1 ||
        EVP_CIPHER_CTX_ctrl(evp, EVP_CTRL_GCM_SET_IVLEN, (int)NONCE_LEN,
                            NULL) != 1 ||
        EVP_DecryptInit_ex(evp, NULL, NULL, key, frame + OFF_NONCE) != 1) {
        goto done;
    }
    if (EVP_DecryptUpdate(evp, NULL, &produced, frame, (int)AAD_SIZE) != 1) {
        goto done;
    }
    if (EVP_DecryptUpdate(evp, plaintext, &produced,
                          frame + HEADER_SIZE, (int)ciphertext_len) != 1) {
        goto done;
    }
    written = produced;

    if (EVP_CIPHER_CTX_ctrl(evp, EVP_CTRL_GCM_SET_TAG, (int)TAG_LEN,
                            (void *)(frame + OFF_TAG)) != 1) {
        goto done;
    }

    if (EVP_DecryptFinal_ex(evp, plaintext + written, &produced) != 1) {
        /* Это штатная ситуация для неверного пароля/подмены кадра:
         * печатать ошибку OpenSSL здесь не нужно. */
        result = DECRYPT_AUTH_FAILED;
        ERR_clear_error();
        goto done;
    }
    written += produced;
    if (written != (int)ciphertext_len) {
        goto done;
    }

    plaintext[written] = '\0';
    *plaintext_len = (size_t)written;

    if (candidate) {
        /* Кэшируем ключ только после успешной проверки тега. */
        memcpy(ctx->peer_salt, frame + OFF_SALT, SALT_LEN);
        memcpy(ctx->peer_key, candidate_key, KEY_LEN);
        ctx->have_peer_key = true;
    }
    result = DECRYPT_OK;

done:
    if (result == DECRYPT_ERROR) {
        log_openssl_error("Ошибка AES-256-GCM при расшифровании");
    }
    secure_zero(candidate_key, sizeof(candidate_key));
    EVP_CIPHER_CTX_free(evp);
    return result;
}

/* ---------- Сеть: подготовка ---------- */

static void fill_sockaddr(struct sockaddr_in *address, uint16_t port,
                          struct in_addr ip)
{
    memset(address, 0, sizeof(*address));
    address->sin_family = AF_INET;
    address->sin_port = htons(port);
    address->sin_addr = ip;
}

static int prepare_transport(const struct options *options,
                             struct chat_session *chat,
                             const char *program)
{
    int fd = -1;
    int one = 1;
    char ip_text[INET_ADDRSTRLEN];

    switch (options->transport) {
    case TRANSPORT_TCP:
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd == -1) {
            perror("socket(AF_INET, SOCK_STREAM)");
            return -1;
        }

        if (tcp_is_listener(options)) {
            struct sockaddr_in local;

            chat->tcp_listener = true;
            if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == -1) {
                fprintf(stderr, "Предупреждение: SO_REUSEADDR: %s\n",
                        strerror(errno));
            }
            fill_sockaddr(&local, options->local_port, (struct in_addr){INADDR_ANY});
            if (bind(fd, (struct sockaddr *)&local, sizeof(local)) == -1) {
                fprintf(stderr, "TCP bind(порт %u): %s\n",
                        (unsigned)options->local_port, strerror(errno));
                close(fd);
                return -1;
            }
            if (listen(fd, 1) == -1) {
                perror("TCP listen");
                close(fd);
                return -1;
            }
            fprintf(stderr, "[tcp] слушаю на 0.0.0.0:%u (ожидаю одно подключение)\n",
                    (unsigned)options->local_port);
        } else {
            fill_sockaddr(&chat->peer, options->peer_port, options->peer_addr);
            if (inet_ntop(AF_INET, &options->peer_addr, ip_text,
                          sizeof(ip_text)) == NULL) {
                snprintf(ip_text, sizeof(ip_text), "?");
            }
            fprintf(stderr, "[tcp] клиент: цель %s:%u\n", ip_text,
                    (unsigned)options->peer_port);
        }
        chat->fd = fd;
        return 0;

    case TRANSPORT_UDP: {
        struct sockaddr_in local;

        fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd == -1) {
            perror("socket(AF_INET, SOCK_DGRAM)");
            return -1;
        }
        fill_sockaddr(&local, options->local_port, (struct in_addr){INADDR_ANY});
        if (bind(fd, (struct sockaddr *)&local, sizeof(local)) == -1) {
            fprintf(stderr, "UDP bind(порт %u): %s\n",
                    (unsigned)options->local_port, strerror(errno));
            close(fd);
            return -1;
        }
        fill_sockaddr(&chat->peer, options->peer_port, options->peer_addr);
        if (inet_ntop(AF_INET, &options->peer_addr, ip_text,
                      sizeof(ip_text)) == NULL) {
            snprintf(ip_text, sizeof(ip_text), "?");
        }
        fprintf(stderr, "[udp] локальный порт %u, партнёр %s:%u\n",
                (unsigned)options->local_port, ip_text,
                (unsigned)options->peer_port);
        chat->fd = fd;
        return 0;
    }

    case TRANSPORT_ICMP: {
        unsigned char id_bytes[2];
        uint16_t id;

        fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
        if (fd == -1) {
            if (errno == EPERM || errno == EACCES) {
                fprintf(stderr,
                        "ICMP: не удалось создать raw socket (%s).\n"
                        "Нужны права root или capability CAP_NET_RAW. Можно выдать "
                        "capability только этой программе:\n"
                        "  sudo setcap cap_net_raw+ep %s\n"
                        "Запускать весь процесс от root необязательно; после "
                        "пересборки capability нужно выставить заново.\n",
                        strerror(errno), program);
            } else {
                fprintf(stderr, "ICMP: socket(AF_INET, SOCK_RAW, IPPROTO_ICMP): %s\n",
                        strerror(errno));
            }
            return -1;
        }

        if (RAND_bytes(id_bytes, (int)sizeof(id_bytes)) != 1) {
            log_openssl_error("RAND_bytes(ICMP id)");
            close(fd);
            return -1;
        }
        memcpy(&id, id_bytes, sizeof(id));
        chat->icmp_echo_id = id;
        chat->icmp_echo_seq = 0U;
        fill_sockaddr(&chat->peer, 0U, options->peer_addr);
        if (inet_ntop(AF_INET, &options->peer_addr, ip_text,
                      sizeof(ip_text)) == NULL) {
            snprintf(ip_text, sizeof(ip_text), "?");
        }
        fprintf(stderr,
                "[icmp] raw socket готов, партнёр %s (ICMP id %u); нужны "
                "CAP_NET_RAW/root\n", ip_text, (unsigned)chat->icmp_echo_id);
        chat->fd = fd;
        return 0;
    }

    default:
        fprintf(stderr, "Неподдерживаемый транспорт\n");
        return -1;
    }
}

static int accept_with_signals(int listen_fd, int signal_read_fd,
                               struct sockaddr_in *peer)
{
    for (;;) {
        struct pollfd fds[2];
        int ready;

        if (g_stop_signal != 0) {
            errno = EINTR;
            return -1;
        }

        fds[0].fd = listen_fd;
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
            fprintf(stderr, "poll(ожидание TCP-клиента): %s\n", strerror(errno));
            return -1;
        }

        if (fds[1].revents & POLLIN) {
            drain_signal_pipe(signal_read_fd, "tcp");
            if (g_stop_signal != 0) {
                errno = EINTR;
                return -1;
            }
        }

        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            int conn;
            socklen_t peer_len = sizeof(*peer);

            conn = accept(listen_fd, (struct sockaddr *)peer, &peer_len);
            if (conn != -1) {
                return conn;
            }
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "accept: %s\n", strerror(errno));
            return -1;
        }
    }
}

/* Неблокирующий connect с ожиданием через poll: так SIGINT/SIGUSR1
 * обрабатываются и во время установки TCP-соединения. */
static int connect_with_signals(int fd, const struct sockaddr_in *peer,
                                int signal_read_fd)
{
    int original_flags;
    int connect_error = 0;
    int result = -1;

    original_flags = fcntl(fd, F_GETFL);
    if (original_flags == -1) {
        perror("fcntl(F_GETFL)");
        return -1;
    }
    if (fcntl(fd, F_SETFL, original_flags | O_NONBLOCK) == -1) {
        perror("fcntl(O_NONBLOCK)");
        return -1;
    }

    if (connect(fd, (const struct sockaddr *)peer, sizeof(*peer)) == -1) {
        if (errno != EINPROGRESS) {
            connect_error = errno;
        } else {
            for (;;) {
                struct pollfd fds[2];
                int ready;

                if (g_stop_signal != 0) {
                    connect_error = EINTR;
                    break;
                }

                fds[0].fd = fd;
                fds[0].events = POLLOUT;
                fds[0].revents = 0;
                fds[1].fd = signal_read_fd;
                fds[1].events = POLLIN;
                fds[1].revents = 0;

                ready = poll(fds, 2, -1);
                if (ready == -1) {
                    if (errno == EINTR) {
                        continue;
                    }
                    connect_error = errno;
                    break;
                }

                if (fds[1].revents & POLLIN) {
                    drain_signal_pipe(signal_read_fd, "tcp");
                    if (g_stop_signal != 0) {
                        connect_error = EINTR;
                        break;
                    }
                }

                if (fds[0].revents & (POLLOUT | POLLERR | POLLHUP)) {
                    int so_error = 0;
                    socklen_t error_len = sizeof(so_error);

                    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error,
                                   &error_len) == -1) {
                        connect_error = errno;
                    } else {
                        connect_error = so_error;
                    }
                    break;
                }
            }
        }
    }

    /* Возвращаем блокирующий режим в любом случае. */
    if (fcntl(fd, F_SETFL, original_flags) == -1) {
        if (connect_error == 0) {
            connect_error = errno;
        }
    }

    if (connect_error == 0) {
        result = 0;
    } else {
        errno = connect_error;
    }
    return result;
}

static int finalize_transport(const struct options *options,
                              struct chat_session *chat, int signal_read_fd)
{
    if (options->transport != TRANSPORT_TCP) {
        return 0;
    }

    if (tcp_is_listener(options)) {
        struct sockaddr_in peer;
        char ip_text[INET_ADDRSTRLEN];
        int conn;

        memset(&peer, 0, sizeof(peer));
        conn = accept_with_signals(chat->fd, signal_read_fd, &peer);
        if (conn == -1) {
            return -1;
        }

        close(chat->fd);
        chat->fd = conn;
        chat->peer = peer;
        chat->tcp_listener = false;
        if (inet_ntop(AF_INET, &peer.sin_addr, ip_text, sizeof(ip_text)) == NULL) {
            snprintf(ip_text, sizeof(ip_text), "?");
        }
        fprintf(stderr, "[tcp] подключение от %s:%u\n", ip_text,
                (unsigned)ntohs(peer.sin_port));
        return 0;
    }

    if (connect_with_signals(chat->fd, &chat->peer, signal_read_fd) == -1) {
        if (g_stop_signal == 0) {
            char ip_text[INET_ADDRSTRLEN];

            if (inet_ntop(AF_INET, &chat->peer.sin_addr, ip_text,
                          sizeof(ip_text)) == NULL) {
                snprintf(ip_text, sizeof(ip_text), "?");
            }
            fprintf(stderr, "[tcp] connect к %s:%u: %s\n", ip_text,
                    (unsigned)ntohs(chat->peer.sin_port), strerror(errno));
        }
        return -1;
    }

    {
        char ip_text[INET_ADDRSTRLEN];

        if (inet_ntop(AF_INET, &chat->peer.sin_addr, ip_text,
                      sizeof(ip_text)) == NULL) {
            snprintf(ip_text, sizeof(ip_text), "?");
        }
        fprintf(stderr, "[tcp] соединение с %s:%u установлено\n", ip_text,
                (unsigned)ntohs(chat->peer.sin_port));
    }
    return 0;
}

/* ---------- Отправка и приём сообщений ---------- */

static void print_text_safely(const char *prefix,
                              const unsigned char *text, size_t length)
{
    size_t i;

    fputs(prefix, stdout);
    for (i = 0; i < length; ++i) {
        unsigned char ch = text[i];

        if (ch >= 0x20U && ch != 0x7fU) {
            fputc((int)ch, stdout);
        } else {
            /* Управляющие символы не отправляем в терминал как есть:
             * это защищает от неожиданных escape-последовательностей. */
            fprintf(stdout, "\\x%02x", (unsigned)ch);
        }
    }
    fputc('\n', stdout);
    fflush(stdout);
}

static int tcp_send_all(int fd, const unsigned char *data, size_t length)
{
    while (length > 0U) {
        ssize_t n = send(fd, data, length, MSG_NOSIGNAL);

        if (n > 0) {
            data += (size_t)n;
            length -= (size_t)n;
            continue;
        }
        if (n == -1 && errno == EINTR) {
            if (g_stop_signal != 0) {
                return -1;
            }
            continue;
        }
        return -1;
    }
    return 0;
}

static uint16_t icmp_checksum(const unsigned char *data, size_t length)
{
    uint32_t sum = 0U;
    size_t i = 0U;

    while (i + 1U < length) {
        sum += (uint32_t)(((uint16_t)data[i] << 8) |
                          (uint16_t)data[i + 1U]);
        i += 2U;
    }
    if (i < length) {
        sum += (uint32_t)((uint16_t)data[i] << 8);
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xffffU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xffffU);
}

static int icmp_send_frame(struct chat_session *chat,
                           const unsigned char *frame, size_t frame_len)
{
    unsigned char packet[ICMP_HEADER_LEN + FRAME_MAX];
    struct icmphdr header;
    size_t packet_len;
    uint16_t sequence;
    uint16_t checksum;
    ssize_t n;

    if (frame_len > FRAME_MAX) {
        errno = EMSGSIZE;
        return -1;
    }

    packet_len = ICMP_HEADER_LEN + frame_len;
    sequence = chat->icmp_echo_seq++;

    memset(&header, 0, sizeof(header));
    header.type = ICMP_ECHO;
    header.code = 0;
    header.un.echo.id = htons(chat->icmp_echo_id);
    header.un.echo.sequence = htons(sequence);

    memcpy(packet, &header, ICMP_HEADER_LEN);
    memcpy(packet + ICMP_HEADER_LEN, frame, frame_len);

    checksum = icmp_checksum(packet, packet_len);
    packet[2] = (unsigned char)((checksum >> 8) & 0xffU);
    packet[3] = (unsigned char)(checksum & 0xffU);

    do {
        n = sendto(chat->fd, packet, packet_len, 0,
                   (const struct sockaddr *)&chat->peer, sizeof(chat->peer));
    } while (n == -1 && errno == EINTR && g_stop_signal == 0);

    if (n == -1) {
        return -1;
    }
    if ((size_t)n != packet_len) {
        errno = EIO;
        return -1;
    }
    return 0;
}

static int chat_send_message(struct chat_session *chat,
                             const unsigned char *text, size_t length)
{
    unsigned char frame[FRAME_MAX];
    size_t frame_len = 0U;
    ssize_t n;

    if (crypto_encrypt(&chat->crypto, text, length, frame, &frame_len) != 0) {
        return -1;
    }

    switch (chat->transport) {
    case TRANSPORT_TCP:
        if (tcp_send_all(chat->fd, frame, frame_len) == -1) {
            if (g_stop_signal == 0) {
                if (errno == EPIPE || errno == ECONNRESET) {
                    fprintf(stderr,
                            "[tcp] соединение закрыто (EPIPE/ECONNRESET); "
                            "сообщение не отправлено\n");
                } else {
                    fprintf(stderr, "[tcp] send: %s\n", strerror(errno));
                }
            }
            return -1;
        }
        break;

    case TRANSPORT_UDP:
        do {
            n = sendto(chat->fd, frame, frame_len, 0,
                       (const struct sockaddr *)&chat->peer,
                       sizeof(chat->peer));
        } while (n == -1 && errno == EINTR && g_stop_signal == 0);
        if (n == -1) {
            fprintf(stderr, "[udp] sendto: %s\n", strerror(errno));
            return -1;
        }
        if ((size_t)n != frame_len) {
            fprintf(stderr, "[udp] sendto отправил неполную датаграмму\n");
            return -1;
        }
        break;

    case TRANSPORT_ICMP:
        if (icmp_send_frame(chat, frame, frame_len) == -1) {
            if (g_stop_signal == 0) {
                fprintf(stderr, "[icmp] sendto: %s\n", strerror(errno));
            }
            return -1;
        }
        break;

    default:
        return -1;
    }

    print_text_safely("[вы] ", text, length);
    return 0;
}

static void report_auth_failure(void)
{
    fprintf(stderr,
            "[чат] Ошибка проверки тега: неверный пароль или кадр изменён; "
            "сообщение отброшено\n");
    fflush(stderr);
}

/* Расшифровывает и печатает один полный кадр. */
static int handle_encrypted_frame(struct chat_session *chat,
                                  const unsigned char *frame, size_t frame_len)
{
    unsigned char plaintext[MAX_MESSAGE + 1U];
    size_t plaintext_len = 0U;
    enum decrypt_result result;

    result = crypto_decrypt(&chat->crypto, frame, frame_len,
                            plaintext, &plaintext_len);
    if (result == DECRYPT_AUTH_FAILED) {
        report_auth_failure();
        return 0;
    }
    if (result != DECRYPT_OK) {
        fprintf(stderr, "[чат] не удалось обработать кадр\n");
        return -1;
    }

    print_text_safely("[собеседник] ", plaintext, plaintext_len);
    return 0;
}

/* TCP: поток байт. Накапливаем данные и выделяем целые кадры по длине из
 * заголовка; частичные recv() обрабатываются естественно. */
static int tcp_receive(struct chat_session *chat)
{
    size_t room = sizeof(chat->tcp_buffer) - chat->tcp_buffer_len;
    ssize_t n;

    if (room == 0U) {
        fprintf(stderr, "[tcp] переполнен буфер кадра (нарушен протокол)\n");
        return -1;
    }

    n = recv(chat->fd, chat->tcp_buffer + chat->tcp_buffer_len, room, 0);
    if (n == 0) {
        fprintf(stderr, "[tcp] собеседник закрыл соединение\n");
        return 1;
    }
    if (n == -1) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        fprintf(stderr, "[tcp] recv: %s\n", strerror(errno));
        return -1;
    }
    chat->tcp_buffer_len += (size_t)n;

    for (;;) {
        size_t total = 0U;
        uint16_t ciphertext_len = 0U;
        int parsed;

        if (chat->tcp_buffer_len < HEADER_SIZE) {
            break;
        }
        parsed = frame_parse(chat->tcp_buffer, chat->tcp_buffer_len,
                             &total, &ciphertext_len);
        if (parsed == -1) {
            fprintf(stderr,
                    "[tcp] нарушен формат кадра — поток нельзя восстановить\n");
            return -1;
        }
        if (parsed == 0) {
            break;
        }
        (void)ciphertext_len;

        if (handle_encrypted_frame(chat, chat->tcp_buffer, total) == -1) {
            return -1;
        }
        memmove(chat->tcp_buffer, chat->tcp_buffer + total,
                chat->tcp_buffer_len - total);
        chat->tcp_buffer_len -= total;
    }

    return 0;
}

static int udp_receive(struct chat_session *chat)
{
    unsigned char datagram[65536];
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    ssize_t n;

    n = recvfrom(chat->fd, datagram, sizeof(datagram), 0,
                 (struct sockaddr *)&from, &from_len);
    if (n == -1) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        fprintf(stderr, "[udp] recvfrom: %s\n", strerror(errno));
        return -1;
    }

    if (from.sin_addr.s_addr != chat->peer.sin_addr.s_addr ||
        from.sin_port != chat->peer.sin_port) {
        char from_ip[INET_ADDRSTRLEN];
        char peer_ip[INET_ADDRSTRLEN];

        if (inet_ntop(AF_INET, &from.sin_addr, from_ip,
                      sizeof(from_ip)) == NULL) {
            snprintf(from_ip, sizeof(from_ip), "?");
        }
        if (inet_ntop(AF_INET, &chat->peer.sin_addr, peer_ip,
                      sizeof(peer_ip)) == NULL) {
            snprintf(peer_ip, sizeof(peer_ip), "?");
        }
        fprintf(stderr,
                "[udp] датаграмма от %s:%u проигнорирована (ожидается %s:%u)\n",
                from_ip, (unsigned)ntohs(from.sin_port),
                peer_ip, (unsigned)ntohs(chat->peer.sin_port));
        return 0;
    }

    if (n < (ssize_t)HEADER_SIZE || n > (ssize_t)FRAME_MAX) {
        return 0;
    }

    {
        size_t total = 0U;
        uint16_t ciphertext_len = 0U;

        if (frame_parse(datagram, (size_t)n, &total, &ciphertext_len) != 1 ||
            total != (size_t)n) {
            return 0;
        }
        (void)ciphertext_len;
        if (handle_encrypted_frame(chat, datagram, total) == -1) {
            return -1;
        }
    }

    return 0;
}

/* ICMP: на Linux raw socket с IPPROTO_ICMP при приёме получает IPv4-заголовок.
 * Проверяем отправителя, тип/код, а от собственных кадров отличаем по соли
 * нашего экземпляра. */
static int icmp_receive(struct chat_session *chat)
{
    unsigned char packet[65536];
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    struct iphdr ip_header;
    struct icmphdr icmp_header;
    size_t ihl;
    size_t ip_total;
    size_t icmp_len;
    size_t payload_len;
    ssize_t n;

    n = recvfrom(chat->fd, packet, sizeof(packet), 0,
                 (struct sockaddr *)&from, &from_len);
    if (n == -1) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        fprintf(stderr, "[icmp] recvfrom: %s\n", strerror(errno));
        return -1;
    }
    if (n <= 0) {
        return 0;
    }

    /* Пакеты не от заданного узла отбрасываем. */
    if (from.sin_addr.s_addr != chat->peer.sin_addr.s_addr) {
        return 0;
    }
    if ((size_t)n < sizeof(ip_header)) {
        return 0;
    }
    memcpy(&ip_header, packet, sizeof(ip_header));
    if (ip_header.version != 4U) {
        return 0;
    }
    ihl = (size_t)ip_header.ihl * 4U;
    if (ihl < sizeof(ip_header) || ip_header.protocol != IPPROTO_ICMP) {
        return 0;
    }
    if (ip_header.saddr != chat->peer.sin_addr.s_addr) {
        return 0;
    }

    ip_total = (size_t)ntohs(ip_header.tot_len);
    if (ip_total < ihl + ICMP_HEADER_LEN || ip_total > (size_t)n) {
        return 0;
    }
    if (ihl + ICMP_HEADER_LEN > (size_t)n) {
        return 0;
    }

    memcpy(&icmp_header, packet + ihl, ICMP_HEADER_LEN);

    /* Только Echo Request (8/0). Ответы ядра (Echo Reply 0/0), ошибки и
     * служебные ICMP-пакеты игнорируются. */
    if (icmp_header.type != ICMP_ECHO || icmp_header.code != 0) {
        return 0;
    }

    icmp_len = ip_total - ihl;
    payload_len = icmp_len - ICMP_HEADER_LEN;
    if (payload_len < HEADER_SIZE) {
        return 0;
    }

    {
        size_t total = 0U;
        uint16_t ciphertext_len = 0U;

        if (frame_parse(packet + ihl + ICMP_HEADER_LEN, payload_len,
                        &total, &ciphertext_len) != 1 ||
            total != payload_len) {
            return 0;
        }
        (void)ciphertext_len;

        /* Собственный Echo Request мог быть доставлен локально (особенно на
         * loopback). Его кадр содержит соль этого же процесса. Проверяем это
         * до расшифровки; идентификатор ICMP для фильтра не используем, чтобы
         * не отбросить чужой пакет со случайно совпавшим id. */
        if (memcmp(packet + ihl + ICMP_HEADER_LEN + OFF_SALT,
                   chat->crypto.local_salt, SALT_LEN) == 0) {
            return 0;
        }

        if (handle_encrypted_frame(chat, packet + ihl + ICMP_HEADER_LEN,
                                   total) == -1) {
            return -1;
        }
    }

    return 0;
}

static int chat_receive(struct chat_session *chat)
{
    switch (chat->transport) {
    case TRANSPORT_TCP:  return tcp_receive(chat);
    case TRANSPORT_UDP:  return udp_receive(chat);
    case TRANSPORT_ICMP: return icmp_receive(chat);
    default:             return -1;
    }
}

/* ---------- Главный цикл чата ---------- */

enum input_action {
    INPUT_CONTINUE = 0,
    INPUT_QUIT = 1,
    INPUT_SEND_FAILED = -1
};

static void input_line_reset(struct chat_session *chat)
{
    chat->input_line_len = 0U;
    chat->input_overflow = false;
    chat->input_line[0] = '\0';
}

static enum input_action process_input_byte(struct chat_session *chat,
                                            unsigned char ch)
{
    if (ch != '\n') {
        if (chat->input_overflow) {
            return INPUT_CONTINUE;
        }
        if (ch == '\0') {
            chat->input_overflow = true;
            return INPUT_CONTINUE;
        }
        if (chat->input_line_len >= MAX_MESSAGE) {
            chat->input_overflow = true;
            return INPUT_CONTINUE;
        }
        chat->input_line[chat->input_line_len++] = (char)ch;
        return INPUT_CONTINUE;
    }

    if (chat->input_overflow) {
        fprintf(stderr, "[чат] сообщение длиннее %u байт — пропущено\n",
                (unsigned)MAX_MESSAGE);
        input_line_reset(chat);
        return INPUT_CONTINUE;
    }

    if (chat->input_line_len > 0U &&
        chat->input_line[chat->input_line_len - 1U] == '\r') {
        --chat->input_line_len;
    }
    chat->input_line[chat->input_line_len] = '\0';

    if (chat->input_line_len == 0U) {
        input_line_reset(chat);
        return INPUT_CONTINUE;
    }
    if (strcmp((const char *)chat->input_line, "/quit") == 0) {
        input_line_reset(chat);
        return INPUT_QUIT;
    }

    if (chat_send_message(chat, chat->input_line,
                          chat->input_line_len) == -1) {
        input_line_reset(chat);
        return INPUT_SEND_FAILED;
    }

    input_line_reset(chat);
    return INPUT_CONTINUE;
}

static int run_chat(struct chat_session *chat, int signal_read_fd)
{
    int exit_status = EXIT_SUCCESS;

    input_line_reset(chat);
    chat->tcp_buffer_len = 0U;

    fprintf(stderr,
            "Чат (%s) готов. Вводите сообщения; /quit — выход, Ctrl+D — EOF, "
            "SIGINT/SIGTERM — завершение.\n", transport_name(chat->transport));
    fflush(stderr);

    for (;;) {
        struct pollfd fds[3];
        int ready;

        if (g_stop_signal != 0) {
            exit_status = 128 + (int)g_stop_signal;
            break;
        }

        fds[0].fd = STDIN_FILENO;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = chat->fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;
        fds[2].fd = signal_read_fd;
        fds[2].events = POLLIN;
        fds[2].revents = 0;

        ready = poll(fds, 3, -1);
        if (ready == -1) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[чат] poll: %s\n", strerror(errno));
            exit_status = EXIT_FAILURE;
            break;
        }

        if (fds[2].revents & POLLIN) {
            drain_signal_pipe(signal_read_fd, "чат");
            if (g_stop_signal != 0) {
                exit_status = 128 + (int)g_stop_signal;
                break;
            }
        }

        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char ch;
            ssize_t n = read(STDIN_FILENO, &ch, 1U);

            if (n == 1) {
                enum input_action action = process_input_byte(chat, ch);

                if (action == INPUT_QUIT) {
                    break;
                }
                if (action == INPUT_SEND_FAILED) {
                    if (g_stop_signal != 0) {
                        exit_status = 128 + (int)g_stop_signal;
                        break;
                    }
                    if (chat->transport == TRANSPORT_TCP) {
                        exit_status = EXIT_FAILURE;
                        break;
                    }
                    /* Для UDP/ICMP потеря одного сообщения не завершает чат. */
                }
            } else if (n == 0) {
                fprintf(stderr, "[чат] EOF на stdin — завершаю работу\n");
                break;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            } else {
                fprintf(stderr, "[чат] read(stdin): %s\n", strerror(errno));
                exit_status = EXIT_FAILURE;
                break;
            }
        }

        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            int result = chat_receive(chat);

            if (result == 1) {
                /* Для TCP: собеседник закрыл соединение, это штатный конец. */
                break;
            }
            if (result == -1) {
                if (g_stop_signal != 0) {
                    exit_status = 128 + (int)g_stop_signal;
                } else {
                    exit_status = EXIT_FAILURE;
                }
                break;
            }
        }

        if (fds[0].revents & POLLNVAL || fds[1].revents & POLLNVAL) {
            fprintf(stderr, "[чат] недопустимый дескриптор в poll\n");
            exit_status = EXIT_FAILURE;
            break;
        }
    }

    if (g_stop_signal != 0) {
        exit_status = 128 + (int)g_stop_signal;
    }

    input_line_reset(chat);
    return exit_status;
}

/* ---------- main ---------- */

int main(int argc, char **argv)
{
    struct options options;
    struct chat_session chat;
    enum parse_result parsed;
    sigset_t block_mask;
    sigset_t old_mask;
    int signal_pipe[2] = {-1, -1};
    int exit_status = EXIT_FAILURE;
    size_t i;

    parsed = parse_options(argc, argv, &options);
    if (parsed == PARSE_HELP) {
        return EXIT_SUCCESS;
    }
    if (parsed != PARSE_OK) {
        fprintf(stderr, "Подсказка: %s -h\n", argv[0]);
        return EXIT_FAILURE;
    }

    memset(&chat, 0, sizeof(chat));
    chat.fd = -1;
    chat.transport = options.transport;

    if (make_signal_pipe(signal_pipe) == -1) {
        perror("pipe(сигнальный)");
        return EXIT_FAILURE;
    }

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

    if (prepare_transport(&options, &chat, argv[0]) == -1) {
        goto cleanup;
    }

    if (read_password(chat.crypto.password, sizeof(chat.crypto.password),
                      &chat.crypto.password_len) == -1) {
        if (g_stop_signal != 0) {
            exit_status = 128 + (int)g_stop_signal;
        }
        goto cleanup;
    }

    fprintf(stderr, "[крипто] вырабатываю ключ (PBKDF2-HMAC-SHA256, %d итераций)...\n",
            PBKDF2_ITERATIONS);
    fflush(stderr);
    if (crypto_prepare(&chat.crypto) == -1) {
        if (g_stop_signal != 0) {
            exit_status = 128 + (int)g_stop_signal;
        }
        goto cleanup;
    }
    if (g_stop_signal != 0) {
        exit_status = 128 + (int)g_stop_signal;
        goto cleanup;
    }

    if (finalize_transport(&options, &chat, signal_pipe[0]) == -1) {
        if (g_stop_signal != 0) {
            exit_status = 128 + (int)g_stop_signal;
        }
        goto cleanup;
    }

    exit_status = run_chat(&chat, signal_pipe[0]);
    if (g_stop_signal != 0) {
        exit_status = 128 + (int)g_stop_signal;
    }

cleanup:
    if (g_stop_signal != 0) {
        exit_status = 128 + (int)g_stop_signal;
    }

    if (chat.fd >= 0) {
        close(chat.fd);
        chat.fd = -1;
    }
    crypto_destroy(&chat.crypto);
    /* Если завершающий сигнал прервал ввод пароля/соединение, сообщение
     * могло остаться в self-pipe. */
    drain_signal_pipe(signal_pipe[0], "чат");
    close_fd(&signal_pipe[0]);
    close_fd(&signal_pipe[1]);
    return exit_status;
}
