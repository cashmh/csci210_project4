#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

struct message {
    char source[50];
    char target[50];
    char msg[200];
};

static int openFifo(int directory, const char *name, int flags)
{
    int fd = openat(directory, name, flags | O_CLOEXEC | O_NOFOLLOW);
    if (fd == -1) {
        return -1;
    }

    struct stat info;
    if (fstat(fd, &info) == -1) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    if (!S_ISFIFO(info.st_mode)) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    return fd;
}

// A FIFO can exist before its reader has started.
static int openWriter(int directory, const char *name)
{
    int fd = openFifo(directory, name, O_WRONLY | O_NONBLOCK);
    for (int attempts = 0; fd == -1 && errno == ENXIO && attempts < 200; attempts++) {
        usleep(25000);
        fd = openFifo(directory, name, O_WRONLY | O_NONBLOCK);
    }
    return fd;
}

static void terminate(int sig)
{
    (void)sig;
    const char line[] = "Exiting....\n";
    write(STDOUT_FILENO, line, sizeof line - 1);
    _exit(0);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, terminate);

    // Linux allows opening a FIFO read-write to keep its read end alive.
    int server = openFifo(AT_FDCWD, "serverFIFO", O_RDWR);
    if (server == -1) {
        perror("serverFIFO");
        return 1;
    }

    struct message request;
    for (;;) {
        ssize_t n = read(server, &request, sizeof request);
        if (n == -1 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        if (n != sizeof request) {
            continue;
        }

        request.source[sizeof request.source - 1] = '\0';
        request.target[sizeof request.target - 1] = '\0';
        request.msg[sizeof request.msg - 1] = '\0';

        if (!*request.target || strchr(request.target, '/')
            || !strcmp(request.target, ".") || !strcmp(request.target, "..")
            || !strcmp(request.target, "serverFIFO")) {
            continue;
        }

        printf("Received a request from %s to send the message %s to %s.\n",
               request.source, request.msg, request.target);
        fflush(stdout);

        int target = openWriter(AT_FDCWD, request.target);
        if (target == -1) {
            perror(request.target);
            continue;
        }
        if (write(target, &request, sizeof request) != sizeof request) {
            perror("server: write");
        }
        close(target);
    }

    close(server);
    return 0;
}
