/* Safe ELF self-extracting runner (no shell invocation) */
#define _XOPEN_SOURCE 700
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PAYLOAD_OFFSET
#define PAYLOAD_OFFSET 0L
#endif

static int remove_entry(const char* fpath, const struct stat* sb, int typeflag, struct FTW* ftwbuf) {
    (void)sb;
    (void)typeflag;
    (void)ftwbuf;
    return remove(fpath);
}

static void cleanup_dir(const char* dir) {
    if (dir && dir[0] == '/') {
        nftw(dir, remove_entry, 64, FTW_DEPTH | FTW_PHYS);
    }
}

int main(int argc, char** argv) {
    char self_path[4096];
    ssize_t len = readlink("/proc/self/exe", self_path, sizeof(self_path) - 1);
    if (len <= 0) return 1;
    self_path[len] = '\0';

    umask(0077);
    char tmpdir[] = "/tmp/cineview-app-XXXXXX";
    if (!mkdtemp(tmpdir)) return 1;
    if (chmod(tmpdir, 0700) != 0) {
        cleanup_dir(tmpdir);
        return 1;
    }

    int self_fd = open(self_path, O_RDONLY | O_CLOEXEC);
    if (self_fd < 0) {
        cleanup_dir(tmpdir);
        return 1;
    }
    if (lseek(self_fd, (off_t)PAYLOAD_OFFSET, SEEK_SET) < 0) {
        close(self_fd);
        cleanup_dir(tmpdir);
        return 1;
    }

    pid_t tar_pid = fork();
    if (tar_pid < 0) {
        close(self_fd);
        cleanup_dir(tmpdir);
        return 1;
    }
    if (tar_pid == 0) {
        if (dup2(self_fd, STDIN_FILENO) < 0) _exit(127);
        close(self_fd);
        execlp("tar", "tar", "-xz", "--no-same-owner", "--no-same-permissions", "-C", tmpdir, (char*)NULL);
        _exit(127);
    }
    close(self_fd);

    int tar_status = 0;
    if (waitpid(tar_pid, &tar_status, 0) < 0 || !WIFEXITED(tar_status) || WEXITSTATUS(tar_status) != 0) {
        cleanup_dir(tmpdir);
        return 1;
    }

    char apprun[4096];
    int n = snprintf(apprun, sizeof(apprun), "%s/AppRun", tmpdir);
    if (n <= 0 || (size_t)n >= sizeof(apprun)) {
        cleanup_dir(tmpdir);
        return 1;
    }

    char** child_argv = calloc((size_t)argc + 1, sizeof(char*));
    if (!child_argv) {
        cleanup_dir(tmpdir);
        return 1;
    }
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
    free(child_argv);

    int status = 0;
    if (pid > 0) {
        waitpid(pid, &status, 0);
    }
    cleanup_dir(tmpdir);
    return (pid > 0 && WIFEXITED(status)) ? WEXITSTATUS(status) : 1;
}
