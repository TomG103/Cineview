/*
 * AppImage Type 2 SquashFS 4.0 Runtime for Cineview
 * - ELF e_ident[8..10] stamped with AI\x02 (0x41 0x49 0x02) during build
 * - Embedded SquashFS 4.0 (zlib) reader — zero external tar/unsquashfs/FUSE binary required
 * - Supports --appimage-extract, --appimage-offset, --appimage-mount,
 *   --appimage-version, --appimage-help, and --appimage-extract-and-run
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#ifndef PAYLOAD_OFFSET
#define PAYLOAD_OFFSET 0L
#endif

#define SQFS_MAGIC          0x73717368U
#define SQFS_ZLIB           1U
#define SQFS_META_SIZE      8192U
#define SQFS_DIR_TYPE       1U
#define SQFS_REG_TYPE       2U
#define SQFS_SYMLINK_TYPE   3U
#define MAX_UNPACK_BYTES    (900ULL * 1024ULL * 1024ULL)
#define MAX_TREE_DEPTH      32

#pragma pack(push, 1)
typedef struct {
    uint32_t s_magic;
    uint32_t inodes;
    uint32_t mkfs_time;
    uint32_t block_size;
    uint32_t fragments;
    uint16_t compression;
    uint16_t block_log;
    uint16_t flags;
    uint16_t no_ids;
    uint16_t s_major;
    uint16_t s_minor;
    uint64_t root_inode;
    uint64_t bytes_used;
    uint64_t id_table_start;
    uint64_t xattr_id_table_start;
    uint64_t inode_table_start;
    uint64_t directory_table_start;
    uint64_t fragment_table_start;
    uint64_t export_table_start;
} SqfsSuper;

typedef struct {
    uint16_t inode_type;
    uint16_t mode;
    uint16_t uid;
    uint16_t guid;
    uint32_t mtime;
    uint32_t inode_number;
} SqfsInodeCommon;

typedef struct {
    uint32_t start_block;
    uint32_t nlink;
    uint16_t file_size;
    uint16_t offset;
    uint32_t parent_inode;
} SqfsDirInodeBody;

typedef struct {
    uint32_t start_block;
    uint32_t fragment;
    uint32_t offset;
    uint32_t file_size;
} SqfsRegInodeBody;

typedef struct {
    uint32_t nlink;
    uint32_t symlink_size;
} SqfsSymlinkBody;

typedef struct {
    uint32_t count;
    uint32_t start_block;
    uint32_t inode_number;
} SqfsDirHeader;

typedef struct {
    uint16_t offset;
    int16_t  inode_offset;
    uint16_t type;
    uint16_t size;
} SqfsDirEntry;
#pragma pack(pop)

typedef struct {
    int      fd;
    uint64_t next_disk_off;
    uint8_t  buf[SQFS_META_SIZE];
    size_t   buf_len;
    size_t   buf_pos;
} MetaReader;

static volatile sig_atomic_t g_child_pid = 0;
static volatile sig_atomic_t g_got_stop = 0;

static void on_term_signal(int sig) {
    g_got_stop = 1;
    pid_t c = (pid_t)g_child_pid;
    if (c > 0) {
        kill(c, sig);
    }
}

static int pread_exact(int fd, void* dst, size_t len, uint64_t off) {
    uint8_t* p = (uint8_t*)dst;
    size_t done = 0;
    while (done < len) {
        ssize_t r = pread(fd, p + done, len - done, (off_t)(off + done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        done += (size_t)r;
    }
    return 0;
}

static int write_exact(int fd, const void* src, size_t len) {
    const uint8_t* p = (const uint8_t*)src;
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, p + done, len - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        done += (size_t)w;
    }
    return 0;
}

static int meta_load_block(MetaReader* mr, uint64_t disk_off) {
    uint16_t hdr = 0;
    if (pread_exact(mr->fd, &hdr, sizeof(hdr), disk_off) != 0) return -1;
    uint16_t clen = (uint16_t)(hdr & 0x7FFFU);
    int uncomp = (hdr & 0x8000U) != 0;
    if (clen == 0 || clen > SQFS_META_SIZE) return -1;

    if (uncomp) {
        if (pread_exact(mr->fd, mr->buf, clen, disk_off + 2) != 0) return -1;
        mr->buf_len = clen;
    } else {
        uint8_t cbuf[SQFS_META_SIZE];
        if (pread_exact(mr->fd, cbuf, clen, disk_off + 2) != 0) return -1;
        uLongf dlen = SQFS_META_SIZE;
        if (uncompress(mr->buf, &dlen, cbuf, clen) != Z_OK || dlen == 0 || dlen > SQFS_META_SIZE) {
            return -1;
        }
        mr->buf_len = (size_t)dlen;
    }
    mr->buf_pos = 0;
    mr->next_disk_off = disk_off + 2 + clen;
    return 0;
}

static int meta_init(MetaReader* mr, int fd, uint64_t table_abs_start, uint64_t block_rel, uint16_t inner_off) {
    memset(mr, 0, sizeof(*mr));
    mr->fd = fd;
    if (meta_load_block(mr, table_abs_start + block_rel) != 0) return -1;
    if (inner_off >= mr->buf_len) return -1;
    mr->buf_pos = inner_off;
    return 0;
}

static int meta_read(MetaReader* mr, void* dst, size_t len) {
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < len) {
        if (mr->buf_pos >= mr->buf_len) {
            if (meta_load_block(mr, mr->next_disk_off) != 0) return -1;
        }
        size_t avail = mr->buf_len - mr->buf_pos;
        size_t take = (len - done < avail) ? (len - done) : avail;
        memcpy(out + done, mr->buf + mr->buf_pos, take);
        mr->buf_pos += take;
        done += take;
    }
    return 0;
}

static int is_safe_entry_name(const char* name) {
    if (!name || !name[0]) return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    if (strchr(name, '/') != NULL) return 0;
    return 1;
}

static int is_safe_rel_symlink(const char* target, int depth_from_root) {
    if (!target || !target[0] || target[0] == '/') return 0;
    int lvl = depth_from_root;
    const char* p = target;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char* seg = p;
        while (*p && *p != '/') p++;
        size_t slen = (size_t)(p - seg);
        if (slen == 1 && seg[0] == '.') continue;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            lvl--;
            if (lvl < 0) return 0;
        } else {
            lvl++;
        }
    }
    return 1;
}

static int remove_entry(const char* fpath, const struct stat* sb, int typeflag, struct FTW* ftwbuf) {
    (void)sb;
    (void)typeflag;
    (void)ftwbuf;
    chmod(fpath, 0700);
    return remove(fpath);
}

static void cleanup_dir(const char* dir) {
    if (dir && dir[0]) {
        nftw(dir, remove_entry, 64, FTW_DEPTH | FTW_PHYS);
    }
}

typedef struct {
    int        fd;
    uint64_t   base_off;
    SqfsSuper  sb;
    uint64_t   unpacked_bytes;
    int        preserve_world_read;
} ExtractCtx;

static int extract_inode(ExtractCtx* ctx, uint64_t inode_ref, const char* dst_path, int depth) {
    if (depth > MAX_TREE_DEPTH) return -1;

    uint64_t blk_rel = (inode_ref >> 16) & 0xFFFFFFFFULL;
    uint16_t in_off = (uint16_t)(inode_ref & 0xFFFFU);
    MetaReader ino_mr;
    if (meta_init(&ino_mr, ctx->fd, ctx->base_off + ctx->sb.inode_table_start, blk_rel, in_off) != 0) {
        return -1;
    }

    SqfsInodeCommon com;
    if (meta_read(&ino_mr, &com, sizeof(com)) != 0) return -1;
    mode_t perm = (mode_t)(com.mode & 0777U);

    if (com.inode_type == SQFS_DIR_TYPE) {
        SqfsDirInodeBody dbody;
        if (meta_read(&ino_mr, &dbody, sizeof(dbody)) != 0) return -1;
        if (mkdir(dst_path, 0700) != 0 && errno != EEXIST) return -1;

        uint32_t raw_dir_bytes = (dbody.file_size >= 3) ? (uint32_t)(dbody.file_size - 3) : 0;
        if (raw_dir_bytes > 0) {
            MetaReader dir_mr;
            if (meta_init(&dir_mr, ctx->fd, ctx->base_off + ctx->sb.directory_table_start,
                          dbody.start_block, dbody.offset) != 0) {
                return -1;
            }
            uint32_t consumed = 0;
            while (consumed < raw_dir_bytes) {
                SqfsDirHeader dhdr;
                if (consumed + sizeof(dhdr) > raw_dir_bytes) return -1;
                if (meta_read(&dir_mr, &dhdr, sizeof(dhdr)) != 0) return -1;
                consumed += (uint32_t)sizeof(dhdr);
                if (dhdr.count > 255) return -1;

                for (uint32_t i = 0; i <= dhdr.count; ++i) {
                    SqfsDirEntry dent;
                    if (consumed + sizeof(dent) > raw_dir_bytes) return -1;
                    if (meta_read(&dir_mr, &dent, sizeof(dent)) != 0) return -1;
                    consumed += (uint32_t)sizeof(dent);

                    uint32_t nlen = (uint32_t)dent.size + 1U;
                    if (nlen == 0 || nlen >= NAME_MAX || consumed + nlen > raw_dir_bytes) return -1;
                    char name[NAME_MAX + 1];
                    if (meta_read(&dir_mr, name, nlen) != 0) return -1;
                    name[nlen] = '\0';
                    consumed += nlen;

                    if (!is_safe_entry_name(name)) return -1;
                    char child_path[PATH_MAX];
                    int cn = snprintf(child_path, sizeof(child_path), "%s/%s", dst_path, name);
                    if (cn <= 0 || (size_t)cn >= sizeof(child_path)) return -1;

                    uint64_t child_ref = ((uint64_t)dhdr.start_block << 16) | (uint64_t)dent.offset;
                    if (extract_inode(ctx, child_ref, child_path, depth + 1) != 0) return -1;
                }
            }
        }
        mode_t final_dir_mode = ctx->preserve_world_read ? (perm | 0700) : ((perm & 0700) | 0700);
        chmod(dst_path, final_dir_mode);
        return 0;
    }

    if (com.inode_type == SQFS_REG_TYPE) {
        SqfsRegInodeBody rbody;
        if (meta_read(&ino_mr, &rbody, sizeof(rbody)) != 0) return -1;
        if (rbody.fragment != 0xFFFFFFFFU) return -1;
        if (ctx->unpacked_bytes + rbody.file_size > MAX_UNPACK_BYTES) return -1;
        ctx->unpacked_bytes += rbody.file_size;

        uint32_t bs = ctx->sb.block_size;
        uint32_t nblocks = (rbody.file_size == 0) ? 0 : ((rbody.file_size + bs - 1U) / bs);
        uint32_t* blist = NULL;
        if (nblocks > 0) {
            blist = (uint32_t*)calloc(nblocks, sizeof(uint32_t));
            if (!blist) return -1;
            if (meta_read(&ino_mr, blist, (size_t)nblocks * sizeof(uint32_t)) != 0) {
                free(blist);
                return -1;
            }
        }

        int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (out_fd < 0) {
            free(blist);
            return -1;
        }

        uint8_t* in_buf = (nblocks > 0) ? (uint8_t*)malloc(bs) : NULL;
        uint8_t* out_buf = (nblocks > 0) ? (uint8_t*)malloc(bs) : NULL;
        if (nblocks > 0 && (!in_buf || !out_buf)) {
            free(in_buf);
            free(out_buf);
            free(blist);
            close(out_fd);
            return -1;
        }

        uint64_t disk_pos = ctx->base_off + rbody.start_block;
        uint32_t remaining = rbody.file_size;
        int ok = 0;

        for (uint32_t b = 0; b < nblocks; ++b) {
            uint32_t expect = (remaining < bs) ? remaining : bs;
            uint32_t bval = blist[b];
            uint32_t disk_sz = bval & 0x00FFFFFFU;
            int raw_blk = (bval & (1U << 24)) != 0;

            if (disk_sz == 0) {
                memset(out_buf, 0, expect);
                if (write_exact(out_fd, out_buf, expect) != 0) { ok = -1; break; }
            } else if (raw_blk) {
                if (disk_sz > bs || disk_sz < expect) { ok = -1; break; }
                if (pread_exact(ctx->fd, out_buf, disk_sz, disk_pos) != 0) { ok = -1; break; }
                if (write_exact(out_fd, out_buf, expect) != 0) { ok = -1; break; }
                disk_pos += disk_sz;
            } else {
                if (disk_sz > bs) { ok = -1; break; }
                if (pread_exact(ctx->fd, in_buf, disk_sz, disk_pos) != 0) { ok = -1; break; }
                uLongf dlen = bs;
                if (uncompress(out_buf, &dlen, in_buf, disk_sz) != Z_OK || dlen < expect) {
                    ok = -1;
                    break;
                }
                if (write_exact(out_fd, out_buf, expect) != 0) { ok = -1; break; }
                disk_pos += disk_sz;
            }
            remaining -= expect;
        }

        free(in_buf);
        free(out_buf);
        free(blist);
        mode_t final_mode = ctx->preserve_world_read ? (perm | 0600) : ((perm & 0700) | 0400);
        if (ok == 0 && fchmod(out_fd, final_mode) != 0) ok = -1;
        close(out_fd);
        return ok;
    }

    if (com.inode_type == SQFS_SYMLINK_TYPE) {
        SqfsSymlinkBody sbody;
        if (meta_read(&ino_mr, &sbody, sizeof(sbody)) != 0) return -1;
        if (sbody.symlink_size == 0 || sbody.symlink_size >= PATH_MAX) return -1;
        char target[PATH_MAX];
        if (meta_read(&ino_mr, target, sbody.symlink_size) != 0) return -1;
        target[sbody.symlink_size] = '\0';
        if (!is_safe_rel_symlink(target, depth - 1)) return -1;
        unlink(dst_path);
        if (symlink(target, dst_path) != 0) return -1;
        return 0;
    }

    return -1;
}

static int extract_squashfs_payload(const char* self_path, const char* target_dir, int preserve_world_read) {
    int fd = open(self_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    ExtractCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.fd = fd;
    ctx.base_off = (uint64_t)PAYLOAD_OFFSET;
    ctx.preserve_world_read = preserve_world_read;

    if (pread_exact(fd, &ctx.sb, sizeof(ctx.sb), ctx.base_off) != 0) {
        close(fd);
        return -1;
    }
    if (ctx.sb.s_magic != SQFS_MAGIC || ctx.sb.s_major != 4 || ctx.sb.s_minor != 0 ||
        ctx.sb.compression != SQFS_ZLIB || ctx.sb.block_size < 4096 || ctx.sb.block_size > (1U << 20)) {
        close(fd);
        return -1;
    }

    int rc = extract_inode(&ctx, ctx.sb.root_inode, target_dir, 0);
    close(fd);
    return rc;
}

static void print_appimage_help(const char* prog) {
    printf("AppImage options (Type 2 SquashFS runtime):\n"
           "  --appimage-extract [pattern]  Extract content from embedded SquashFS image into ./squashfs-root\n"
           "  --appimage-extract-and-run    Extract to temporary directory and execute AppRun\n"
           "  --appimage-help               Print this help\n"
           "  --appimage-mount              Mount/expose embedded image and print path until interrupted\n"
           "  --appimage-offset             Print byte offset to start of embedded SquashFS image\n"
           "  --appimage-version            Print version of AppImage Type 2 runtime\n"
           "\nApplication: %s\n", prog);
}

int main(int argc, char** argv) {
    char self_path[PATH_MAX];
    ssize_t slen = readlink("/proc/self/exe", self_path, sizeof(self_path) - 1);
    if (slen <= 0) return 1;
    self_path[slen] = '\0';

    if (argc >= 2 && argv[1] != NULL) {
        if (strcmp(argv[1], "--appimage-offset") == 0) {
            printf("%ld\n", (long)PAYLOAD_OFFSET);
            return 0;
        }
        if (strcmp(argv[1], "--appimage-version") == 0) {
            puts("type2-runtime-cineview-0.5.0");
            return 0;
        }
        if (strcmp(argv[1], "--appimage-help") == 0) {
            print_appimage_help(argv[0]);
            return 0;
        }
        if (strcmp(argv[1], "--appimage-extract") == 0) {
            umask(0022);
            cleanup_dir("squashfs-root");
            if (extract_squashfs_payload(self_path, "squashfs-root", 1) != 0) {
                fprintf(stderr, "Failed to extract SquashFS AppImage payload.\n");
                cleanup_dir("squashfs-root");
                return 1;
            }
            return 0;
        }
        if (strcmp(argv[1], "--appimage-mount") == 0) {
            umask(0077);
            char mntdir[] = "/tmp/cineview-mount-XXXXXX";
            if (!mkdtemp(mntdir)) return 1;
            if (extract_squashfs_payload(self_path, mntdir, 0) != 0) {
                cleanup_dir(mntdir);
                return 1;
            }
            struct sigaction sa;
            memset(&sa, 0, sizeof(sa));
            sa.sa_handler = on_term_signal;
            sigaction(SIGINT, &sa, NULL);
            sigaction(SIGTERM, &sa, NULL);
            sigaction(SIGHUP, &sa, NULL);
            printf("%s\n", mntdir);
            fflush(stdout);
            while (!g_got_stop) {
                pause();
            }
            cleanup_dir(mntdir);
            return 0;
        }
    }

    char owd[PATH_MAX];
    if (!getcwd(owd, sizeof(owd))) {
        strcpy(owd, "/");
    }

    umask(0077);
    char tmpdir[] = "/tmp/cineview-app-XXXXXX";
    if (!mkdtemp(tmpdir)) return 1;
    if (chmod(tmpdir, 0700) != 0) {
        cleanup_dir(tmpdir);
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_term_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    if (extract_squashfs_payload(self_path, tmpdir, 0) != 0) {
        fprintf(stderr, "Error: Could not unpack embedded SquashFS image.\n");
        cleanup_dir(tmpdir);
        return 1;
    }

    char apprun[PATH_MAX];
    int n = snprintf(apprun, sizeof(apprun), "%s/AppRun", tmpdir);
    if (n <= 0 || (size_t)n >= sizeof(apprun)) {
        cleanup_dir(tmpdir);
        return 1;
    }

    setenv("APPIMAGE", self_path, 1);
    setenv("APPDIR", tmpdir, 1);
    setenv("OWD", owd, 1);
    setenv("ARGV0", argv[0] ? argv[0] : self_path, 1);

    char** child_argv = (char**)calloc((size_t)argc + 1, sizeof(char*));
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
        umask(0022);
        execv(apprun, child_argv);
        _exit(127);
    }
    free(child_argv);

    int status = 0;
    if (pid > 0) {
        g_child_pid = (sig_atomic_t)pid;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) break;
        }
        g_child_pid = 0;
    }
    cleanup_dir(tmpdir);
    if (pid > 0 && WIFEXITED(status)) return WEXITSTATUS(status);
    if (pid > 0 && WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}
