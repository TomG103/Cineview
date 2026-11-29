/* Fallback ELF self-extracting runner if appimagetool is unavailable */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char** argv) {
    char self_path[4096];
    ssize_t len = readlink("/proc/self/exe", self_path, sizeof(self_path) - 1);
    if (len <= 0) return 1;
    self_path[len] = '\0';

    char tmpdir[] = "/tmp/cineview-app-XXXXXX";
    if (!mkdtemp(tmpdir)) return 1;

    char cmd[8192];
    snprintf(cmd, sizeof(cmd),
             "tail -c +__OFFSET__ '%s' | tar -xz -C '%s'", self_path, tmpdir);
    if (system(cmd) != 0) return 1;

    char apprun[4096];
    snprintf(apprun, sizeof(apprun), "%s/AppRun", tmpdir);

    char** child_argv = calloc((size_t)argc + 1, sizeof(char*));
    child_argv[0] = apprun;
    int dst = 1;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--appimage-extract-and-run") == 0) continue;
        child_argv[dst++] = argv[i];
    }
    pid_t pid = fork();
    if (pid == 0) {
        execv(apprun, child_argv);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmpdir);
    (void)system(cmd);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
