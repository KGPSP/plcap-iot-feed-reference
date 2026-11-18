/* proces.c */
#include "proces.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "czas.h"

void proces_zamknij_deskryptory(const int *zostaw, size_t n) {
    long maks = sysconf(_SC_OPEN_MAX);
    if (maks < 0 || maks > 4096) maks = 4096;
    for (int fd = 3; fd < maks; fd++) {
        int zachowaj = 0;
        for (size_t i = 0; i < n; i++) zachowaj |= zostaw[i] == fd;
        if (!zachowaj) close(fd);
    }
}

int proces_uruchom(char *const argv[], const char *komenda, const char *funkcja, int timeout_s, char *blad,
                   size_t dlb) {
    int status = 0;
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(blad, dlb, "fork: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            if (dn > 2) close(dn);
        }
        proces_zamknij_deskryptory(NULL, 0);
        setenv("IOT_COMMAND_ID", komenda ? komenda : "-", 1);
        setenv("IOT_FUNKCJA", funkcja ? funkcja : "", 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    int64_t koniec = czas_monotoniczny_us() + (int64_t)timeout_s * US_NA_S;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) {
            snprintf(blad, dlb, "waitpid: %s", strerror(errno));
            return -1;
        }
        if (czas_monotoniczny_us() > koniec) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            snprintf(blad, dlb, "%s: przekroczony limit %d s", argv[0], timeout_s);
            return -1;
        }
        struct timespec ts = {0, 10 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return 0;
    if (WIFEXITED(status))
        snprintf(blad, dlb, "%s zakończył się kodem %d%s", argv[0], WEXITSTATUS(status),
                 WEXITSTATUS(status) == 127 ? " (nie znaleziono programu)" : "");
    else
        snprintf(blad, dlb, "%s przerwany sygnałem", argv[0]);
    return -1;
}
