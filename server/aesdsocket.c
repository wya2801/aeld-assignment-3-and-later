#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <syslog.h>
#include <unistd.h>

#define PORT "9000"
#define DATA_FILE "/var/tmp/aesdsocketdata"
#define BUF_SIZE 1024

static volatile sig_atomic_t exit_requested = 0;

// A function to handle incoming signal and let the process know to start exit
static void handle_signal(int signo)
{
    (void)signo;
    exit_requested = 1;
}

// A function to make sure write everything, since interrupt WILL happen
// Partially copied from my RT course as they are really picky on this
static int write_all(int fd, const char *buf, size_t len)
{
    size_t total = 0;
    while (total < len) {
        ssize_t n = write(fd, buf + total, len - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        total += (size_t)n;
    }
    return 0;
}

// A function to make sure send everything, since interrupt WILL happen
static int send_all(int fd, const char *buf, size_t len)
{
    size_t total = 0;
    while (total < len) {
        ssize_t n = send(fd, buf + total, len - total, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        total += (size_t)n;
    }
    return 0;
}

// log and send the packet
static int append_and_send(int client_fd, const char *data, size_t len)
{
    int data_fd = open(DATA_FILE, O_CREAT | O_RDWR | O_APPEND, 0644);
    if (data_fd < 0) {
        syslog(LOG_ERR, "Failed to open %s: %s", DATA_FILE, strerror(errno));
        return -1;
    }

    if (write_all(data_fd, data, len) != 0) {
        syslog(LOG_ERR, "Failed to write %s: %s", DATA_FILE, strerror(errno));
        close(data_fd);
        return -1;
    }

    if (lseek(data_fd, 0, SEEK_SET) < 0) {
        syslog(LOG_ERR, "Failed to seek %s: %s", DATA_FILE, strerror(errno));
        close(data_fd);
        return -1;
    }

    char send_buf[BUF_SIZE];
    ssize_t n;
    while ((n = read(data_fd, send_buf, sizeof(send_buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR) continue;
            syslog(LOG_ERR, "Failed to read %s: %s", DATA_FILE, strerror(errno));
            close(data_fd);
            return -1;
        }
        if (send_all(client_fd, send_buf, (size_t)n) != 0) {
            syslog(LOG_ERR, "Failed to send response: %s", strerror(errno));
            close(data_fd);
            return -1;
        }
    }

    close(data_fd);
    return 0;
}

// Turn you into a daemon! So it does not occupy in front
static int daemonize(void)
{
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid > 0) exit(0); // My son... | Father! Don't go!

    if (setsid() < 0) return -1;
    if (chdir("/") < 0) return -1;

    int devnull = open("/dev/null", O_RDWR);
    if (devnull < 0) return -1;
    dup2(devnull, STDIN_FILENO);
    dup2(devnull, STDOUT_FILENO);
    dup2(devnull, STDERR_FILENO);
    if (devnull > STDERR_FILENO) close(devnull);
    return 0;
}

// read packet from client to write and send
static void handle_client(int client_fd)
{
    char recv_buf[BUF_SIZE];
    char *packet_buf = NULL;
    size_t packet_len = 0;

    while (1) {
        ssize_t bytes_recv = recv(client_fd, recv_buf, sizeof(recv_buf), 0);
        if (bytes_recv < 0) {
            if (errno == EINTR) {
                if (exit_requested && packet_len == 0) break;
                continue;
            }
            syslog(LOG_ERR, "recv failed: %s", strerror(errno));
            break;
        }
        if (bytes_recv == 0) break;

        char *new_buf = realloc(packet_buf, packet_len + (size_t)bytes_recv);
        if (!new_buf) {
            syslog(LOG_ERR, "realloc failed, discarding packet");
            free(packet_buf);
            packet_buf = NULL;
            packet_len = 0;
            break;
        }
        packet_buf = new_buf;
        memcpy(packet_buf + packet_len, recv_buf, (size_t)bytes_recv);
        packet_len += (size_t)bytes_recv;

        char *newline_pos = NULL;
        while (packet_len > 0 &&
               (newline_pos = memchr(packet_buf, '\n', packet_len)) != NULL) {
            size_t packet_size = (size_t)(newline_pos - packet_buf) + 1;
            if (append_and_send(client_fd, packet_buf, packet_size) != 0) goto cleanup;
            size_t remaining = packet_len - packet_size;
            if (remaining > 0) {
                memmove(packet_buf, newline_pos + 1, remaining);
                packet_len = remaining;
            } else {
                free(packet_buf);
                packet_buf = NULL;
                packet_len = 0;
            }
        }
    }

cleanup:
    free(packet_buf);
}

int main(int argc, char *argv[])
{
    bool daemon_mode = false;
    if (argc == 2 && strcmp(argv[1], "-d") == 0) {
        daemon_mode = true;
    } else if (argc > 1) {
        fprintf(stderr, "Usage: %s [-d]\n", argv[0]);
        return -1;
    }

    openlog("aesdsocket", LOG_PID, LOG_USER);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    if (sigaction(SIGINT, &sa, NULL) != 0 || sigaction(SIGTERM, &sa, NULL) != 0) {
        syslog(LOG_ERR, "sigaction failed: %s", strerror(errno));
        closelog();
        return -1;
    }

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    int rc = getaddrinfo(NULL, PORT, &hints, &res);
    if (rc != 0) {
        syslog(LOG_ERR, "getaddrinfo failed: %s", gai_strerror(rc));
        closelog();
        return -1;
    }

    int server_fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (server_fd < 0) {
        syslog(LOG_ERR, "socket failed: %s", strerror(errno));
        freeaddrinfo(res);
        closelog();
        return -1;
    }

    int opt = 1;
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        syslog(LOG_ERR, "setsockopt failed: %s", strerror(errno));
        close(server_fd);
        freeaddrinfo(res);
        closelog();
        return -1;
    }

    if (bind(server_fd, res->ai_addr, res->ai_addrlen) < 0) {
        syslog(LOG_ERR, "bind failed: %s", strerror(errno));
        close(server_fd);
        freeaddrinfo(res);
        closelog();
        return -1;
    }
    freeaddrinfo(res);

    if (listen(server_fd, 10) < 0) {
        syslog(LOG_ERR, "listen failed: %s", strerror(errno));
        close(server_fd);
        closelog();
        return -1;
    }

    if (daemon_mode) {
        if (daemonize() != 0) {
            syslog(LOG_ERR, "daemonize failed: %s", strerror(errno));
            close(server_fd);
            closelog();
            return -1;
        }
    }

    while (!exit_requested) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            syslog(LOG_ERR, "accept failed: %s", strerror(errno));
            continue;
        }

        char client_ip[INET_ADDRSTRLEN] = "unknown";
        inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
        syslog(LOG_INFO, "Accepted connection from %s", client_ip);

        handle_client(client_fd);

        close(client_fd);
        syslog(LOG_INFO, "Closed connection from %s", client_ip);
    }

    syslog(LOG_INFO, "Caught signal, exiting");
    close(server_fd);
    unlink(DATA_FILE);
    closelog();
    return 0;
}
