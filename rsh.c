#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/stat.h>
#include <string.h>

#define MAX_ARGS 20

extern char **environ;

enum commandIndex {
    INVALID = -1,
    CD = 9,
    EXIT,
    HELP,
    SENDMSG
};

const char *cmd[] = {
    "cp", "touch", "mkdir", "ls", "pwd", "cat",
    "grep", "chmod", "diff", "cd", "exit", "help", "sendmsg", NULL
};

/*
Uses the user's input to determine what command will be used
Called by the switch case in main
*/
int findCMD(const char *command){
    int i = 0;
    while(cmd[i]){
        if(!strcmp(command, cmd[i])){
            return i;
        }
        i++;
    }
    return INVALID;
}

int isAllowed(const char *command){
    return findCMD(command) != INVALID;
}

//prints all possible commands that the user can use
void printHelp(void){
    printf("The allowed commands are:\n");
    int i = 0;
    while(cmd[i]){
        printf("%d: %s\n", i + 1, cmd[i]);
        i++;
    }
}

//changes the shell's current working directory
void changeDirectory(int argc, char *argv[]){
    if (argc > 2) {
        printf("-rsh: cd: too many arguments\n");
    }
    else if (argc == 2) {
        chdir(argv[1]);
    }
}

void runCommand(char *argv[]){
    pid_t pid;

    // Write any shell output before the child writes to stdout.
    fflush(stdout);
    int result = posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ);
    if(result != 0){
        printf("-rsh: %s: %s\n", argv[0], strerror(result));
        return;
    }

    // Wait for the child before reading the next command.
    pid_t finished;
    do {
        finished = waitpid(pid, NULL, 0);
    } while(finished == -1 && errno == EINTR);

    if(finished == -1){
        printf("-rsh: %s: %s\n", argv[0], strerror(errno));
    }
}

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

static int validUsername(const char *name)
{
    return *name && strlen(name) < sizeof(((struct message *)0)->source)
        && !strchr(name, '/') && strcmp(name, ".") && strcmp(name, "..")
        && strcmp(name, "serverFIFO");
}

static void sendMessage(int directory, const char *user, char *rest)
{
    const char *spaces = " \t\r\n";
    char *target = strtok_r(NULL, spaces, &rest);
    if (!target) {
        puts("sendmsg: you have to specify target user");
        return;
    }

    rest += strspn(rest, spaces);
    rest[strcspn(rest, "\r\n")] = '\0';
    if (!*rest) {
        puts("sendmsg: you have to enter a message");
        return;
    }

    struct message request = {0};
    if (!validUsername(target) || strlen(rest) >= sizeof request.msg) {
        fputs("sendmsg: invalid target or message too long\n", stderr);
        return;
    }

    strcpy(request.source, user);
    strcpy(request.target, target);
    strcpy(request.msg, rest);

    int fd = openWriter(directory, "serverFIFO");
    if (fd == -1) {
        perror("sendmsg: serverFIFO");
        return;
    }
    if (write(fd, &request, sizeof request) != sizeof request) {
        perror("sendmsg: write");
    }
    close(fd);
}

static void *messageListener(void *arg)
{
    int fd = *(int *)arg;
    struct message incoming;

    for (;;) {
        ssize_t n = read(fd, &incoming, sizeof incoming);
        if (n == -1 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        if (n == sizeof incoming) {
            printf("Incoming message from %.49s: %.199s\n",
                   incoming.source, incoming.msg);
            fflush(stdout);
        }
    }
    return NULL;
}

int main(int argumentCount, char **arguments){
    if (argumentCount != 2 || !validUsername(arguments[1])) {
        puts("Usage: ./rsh <username>");
        return 1;
    }

    signal(SIGINT, terminate);
    signal(SIGPIPE, SIG_IGN);
    int directory = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory == -1) {
        perror("rsh: working directory");
        return 1;
    }

    // Keeping a writer open lets the listener wait for multiple messages.
    int inbox = openFifo(directory, arguments[1], O_RDWR);
    if (inbox == -1) {
        perror("rsh: inbox");
        close(directory);
        return 1;
    }
    pthread_t listener;
    int result = pthread_create(&listener, NULL, messageListener, &inbox);
    if (result != 0) {
        fprintf(stderr, "rsh: %s\n", strerror(result));
        close(inbox);
        close(directory);
        return 1;
    }

    char *line = NULL;
    size_t lineSize = 0;

    // After scripted input ends, keep receiving messages until SIGINT.
    while(1){
        fprintf(stderr, "rsh>");
        if(getline(&line, &lineSize, stdin) == -1){
            if (feof(stdin)) {
                for (;;) {
                    pause();
                }
            }
            break;
        }

        char *argv[MAX_ARGS + 2];
        int argc = 0;
        char *rest;
        char *word = strtok_r(line, " \t\r\n", &rest);
        if (word && findCMD(word) == SENDMSG) {
            sendMessage(directory, arguments[1], rest);
            fflush(stdout);
            continue;
        }
        while(word != NULL && argc < MAX_ARGS + 1){
            argv[argc++] = word;
            word = strtok_r(NULL, " \t\r\n", &rest);
        }
        argv[argc] = NULL;

        if(argc == 0){
            continue;
        }

        int index = findCMD(argv[0]);
        switch(index){
            case INVALID: printf("NOT ALLOWED!\n"); break;
            case CD: changeDirectory(argc, argv); break;
            case EXIT: goto done;
            case HELP: printHelp(); break;
            default:
                if(word == NULL){
                    runCommand(argv);
                }
                else {
                    printf("-rsh: %s: too many arguments\n", argv[0]);
                }
                break;
        }
        fflush(stdout);
    }

done:
    pthread_cancel(listener);
    pthread_join(listener, NULL);
    close(inbox);
    close(directory);
    free(line);
    return 0;
}
