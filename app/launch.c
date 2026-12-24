#define _GNU_SOURCE

#include "openbor_cfg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <libgen.h>
#include <limits.h>
#include <linux/capability.h>
#include <linux/loop.h>
#include <linux/prctl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef MS_NOSYMFOLLOW
#define MS_NOSYMFOLLOW 256
#endif

static volatile sig_atomic_t g_child_pid = -1;
static volatile sig_atomic_t g_pid1_term_sig = 0;
static int g_wake_write_fd = -1;

static void forward_signal(int sig) {
    pid_t pid = g_child_pid;
    if (pid > 0) {
        kill(pid, sig);
    }
}

static void pid1_signal_handler(int sig) {
    if (sig != SIGCHLD && g_pid1_term_sig == 0) {
        g_pid1_term_sig = sig;
    }
    if (g_wake_write_fd >= 0) {
        int saved = errno;
        ssize_t r = write(g_wake_write_fd, "w", 1);
        (void)r;
        errno = saved;
    }
}

static void install_signal_forwarders(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = forward_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
}

static void install_pid1_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = pid1_signal_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_flags = SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
}

static void reset_signal_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
}

static void set_term_signals_blocked(int blocked, sigset_t *oldset) {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGHUP);
    sigaddset(&set, SIGCHLD);
    sigprocmask(blocked ? SIG_BLOCK : SIG_UNBLOCK, &set, oldset);
}

static int parent_pipe_closed(int death_read_fd) {
    struct pollfd pfd;
    pfd.fd = death_read_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int r = poll(&pfd, 1, 0);
    return (r > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLIN))) ? 1 : 0;
}

static long long monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static int mkdir_p(const char *path, mode_t mode) {
    char buf[PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(buf)) {
        return -1;
    }
    memcpy(buf, path, len + 1);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, mode) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(buf, mode) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static int touch_file(const char *path, mode_t mode) {
    int fd = open(path, O_CREAT | O_WRONLY | O_CLOEXEC, mode);
    if (fd < 0) {
        return -1;
    }
    close(fd);
    return 0;
}

static int write_text_file(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t len = strlen(text);
    ssize_t n = write(fd, text, len);
    int saved = errno;
    close(fd);
    errno = saved;
    return (n == (ssize_t)len) ? 0 : -1;
}

static int setup_userns_maps(uid_t uid, gid_t gid) {
    char uid_map[64];
    char gid_map[64];
    snprintf(uid_map, sizeof(uid_map), "0 %u 1\n", (unsigned)uid);
    snprintf(gid_map, sizeof(gid_map), "0 %u 1\n", (unsigned)gid);
    if (write_text_file("/proc/self/setgroups", "deny\n") != 0 && errno != ENOENT) {
        perror("setgroups");
        return -1;
    }
    if (write_text_file("/proc/self/uid_map", uid_map) != 0) {
        perror("uid_map");
        return -1;
    }
    if (write_text_file("/proc/self/gid_map", gid_map) != 0) {
        perror("gid_map");
        return -1;
    }
    return 0;
}

static int is_initial_uid_map(const char *map) {
    unsigned long a = 0, b = 0, c = 0;
    char extra = '\0';
    return sscanf(map, " %lu %lu %lu %c", &a, &b, &c, &extra) == 3 &&
           a == 0 && b == 0 && c == 4294967295UL;
}

static int is_in_user_namespace(void) {
    FILE *f = fopen("/proc/self/uid_map", "re");
    if (!f) {
        return 0;
    }
    char buf[256] = "";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return !is_initial_uid_map(buf);
}

static void unescape_mountinfo_path(const char *raw, char *out, size_t out_cap) {
    size_t oi = 0;
    for (size_t i = 0; raw[i] && oi + 1 < out_cap; i++) {
        if (raw[i] == '\\' &&
            raw[i + 1] >= '0' && raw[i + 1] <= '3' &&
            raw[i + 2] >= '0' && raw[i + 2] <= '7' &&
            raw[i + 3] >= '0' && raw[i + 3] <= '7') {
            unsigned int v = (unsigned int)((raw[i + 1] - '0') << 6) |
                             (unsigned int)((raw[i + 2] - '0') << 3) |
                             (unsigned int)(raw[i + 3] - '0');
            out[oi++] = (char)v;
            i += 3;
        } else {
            out[oi++] = raw[i];
        }
    }
    out[oi] = '\0';
}

/* Parse /proc/self/mountinfo to find locked VFS flags for a mount target. */
static unsigned long parse_mount_flags_for(const char *target, int *already_ro) {
    FILE *f = fopen("/proc/self/mountinfo", "re");
    *already_ro = 0;
    if (!f) {
        return 0;
    }
    char line[4096];
    unsigned long best_flags = 0;
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char *saveptr = NULL;
        char *fields[8];
        int n = 0;
        char *tok = strtok_r(line, " \t\n", &saveptr);
        while (tok && n < 8) {
            fields[n++] = tok;
            tok = strtok_r(NULL, " \t\n", &saveptr);
        }
        if (n >= 6) {
            char mp[PATH_MAX];
            unescape_mountinfo_path(fields[4], mp, sizeof(mp));
            if (strcmp(mp, target) == 0) {
                found = 1;
                *already_ro = 0;
                best_flags = 0;
                int has_noatime = 0;
                int has_relatime = 0;
                char opts[512];
                snprintf(opts, sizeof(opts), "%s", fields[5]);
                char *opt_save = NULL;
                for (char *o = strtok_r(opts, ",", &opt_save); o; o = strtok_r(NULL, ",", &opt_save)) {
                    if (strcmp(o, "ro") == 0) *already_ro = 1;
                    else if (strcmp(o, "nosuid") == 0) best_flags |= MS_NOSUID;
                    else if (strcmp(o, "nodev") == 0) best_flags |= MS_NODEV;
                    else if (strcmp(o, "noexec") == 0) best_flags |= MS_NOEXEC;
                    else if (strcmp(o, "nosymfollow") == 0) best_flags |= MS_NOSYMFOLLOW;
                    else if (strcmp(o, "noatime") == 0) { best_flags |= MS_NOATIME; has_noatime = 1; }
                    else if (strcmp(o, "nodiratime") == 0) best_flags |= MS_NODIRATIME;
                    else if (strcmp(o, "relatime") == 0) { best_flags |= MS_RELATIME; has_relatime = 1; }
                }
                if (!has_noatime && !has_relatime) {
                    best_flags |= MS_STRICTATIME;
                }
            }
        }
    }
    fclose(f);
    return found ? best_flags : 0;
}

static int remount_ro(const char *target, unsigned long extra_flags,
                      int in_userns, int allow_eperm) {
    int already_ro = 0;
    unsigned long locked = parse_mount_flags_for(target, &already_ro);
    unsigned long flags = MS_REMOUNT | MS_BIND | MS_RDONLY | locked | extra_flags;
    if (mount(NULL, target, NULL, flags, NULL) != 0) {
        if (already_ro) {
            return 0;
        }
        if (in_userns && allow_eperm && (errno == EPERM || errno == EACCES)) {
            return 0;
        }
        return -1;
    }
    return 0;
}

struct str_list {
    char **items;
    size_t count;
};

static void str_list_free(struct str_list *list) {
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i]);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
}

static int cmp_str_len_desc(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    size_t la = strlen(sa);
    size_t lb = strlen(sb);
    if (la != lb) {
        return (lb > la) ? 1 : -1;
    }
    return strcmp(sb, sa);
}

static int bind_ro_recursive(const char *src, const char *dst, unsigned long extra_flags,
                             int in_userns, int allow_target_eperm) {
    if (mount(src, dst, NULL, MS_BIND | MS_REC, NULL) != 0) {
        return -1;
    }
    struct str_list targets = {0};
    FILE *f = fopen("/proc/self/mountinfo", "re");
    if (f) {
        char line[4096];
        size_t dst_len = strlen(dst);
        while (fgets(line, sizeof(line), f)) {
            char *saveptr = NULL;
            char *fields[8];
            int n = 0;
            char *tok = strtok_r(line, " \t\n", &saveptr);
            while (tok && n < 8) {
                fields[n++] = tok;
                tok = strtok_r(NULL, " \t\n", &saveptr);
            }
            if (n >= 5) {
                char mp[PATH_MAX];
                unescape_mountinfo_path(fields[4], mp, sizeof(mp));
                if (strcmp(mp, dst) == 0 ||
                    (strncmp(mp, dst, dst_len) == 0 && mp[dst_len] == '/')) {
                    int seen = 0;
                    for (size_t i = 0; i < targets.count; i++) {
                        if (strcmp(targets.items[i], mp) == 0) {
                            seen = 1;
                            break;
                        }
                    }
                    if (!seen) {
                        char *dup = strdup(mp);
                        if (!dup) {
                            fclose(f);
                            str_list_free(&targets);
                            errno = ENOMEM;
                            return -1;
                        }
                        char **next = realloc(targets.items, (targets.count + 1) * sizeof(char *));
                        if (!next) {
                            free(dup);
                            fclose(f);
                            str_list_free(&targets);
                            errno = ENOMEM;
                            return -1;
                        }
                        targets.items = next;
                        targets.items[targets.count++] = dup;
                    }
                }
            }
        }
        fclose(f);
    }
    if (targets.count == 0) {
        int rc = remount_ro(dst, extra_flags, in_userns, allow_target_eperm);
        str_list_free(&targets);
        return rc;
    }
    qsort(targets.items, targets.count, sizeof(char *), cmp_str_len_desc);
    for (size_t i = 0; i < targets.count; i++) {
        int is_submount = (strcmp(targets.items[i], dst) != 0);
        if (remount_ro(targets.items[i], extra_flags, in_userns,
                       allow_target_eperm || is_submount) != 0) {
            str_list_free(&targets);
            return -1;
        }
    }
    str_list_free(&targets);
    return 0;
}

static int mount_squashfs_loop(const char *sqfs_path, const char *target) {
    int ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    if (ctl < 0) {
        perror("open /dev/loop-control");
        return -1;
    }
    int devnum = ioctl(ctl, LOOP_CTL_GET_FREE);
    close(ctl);
    if (devnum < 0) {
        perror("LOOP_CTL_GET_FREE");
        return -1;
    }
    char loop_dev[64];
    snprintf(loop_dev, sizeof(loop_dev), "/dev/loop%d", devnum);
    int lfd = open(loop_dev, O_RDONLY | O_CLOEXEC);
    if (lfd < 0) {
        perror(loop_dev);
        return -1;
    }
    int sfd = open(sqfs_path, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) {
        perror(sqfs_path);
        close(lfd);
        return -1;
    }
    if (ioctl(lfd, LOOP_SET_FD, sfd) < 0) {
        perror("LOOP_SET_FD");
        close(sfd);
        close(lfd);
        return -1;
    }
    close(sfd);

    struct loop_info64 info;
    memset(&info, 0, sizeof(info));
    if (ioctl(lfd, LOOP_GET_STATUS64, &info) == 0) {
        info.lo_flags |= LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR;
        ioctl(lfd, LOOP_SET_STATUS64, &info);
    }

    if (mount(loop_dev, target, "squashfs", MS_RDONLY | MS_NODEV | MS_NOSUID, NULL) != 0) {
        perror("mount squashfs");
        ioctl(lfd, LOOP_CLR_FD, 0);
        close(lfd);
        return -1;
    }
    close(lfd);
    return 0;
}

static char *run_gizlet_input_resolve(void) {
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
        return NULL;
    }
    pid_t parent_pid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }
    if (pid == 0) {
        (void)prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent_pid) {
            _exit(127);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pipefd[0]);
        close(pipefd[1]);
        char *argv[] = {"gizlet", "input", "resolve", "--sh", NULL};
        execvp("gizlet", argv);
        _exit(127);
    }
    close(pipefd[1]);
    size_t cap = 16384;
    size_t len = 0;
    char *buf = malloc(cap);
    if (buf) {
        ssize_t n;
        while ((n = read(pipefd[0], buf + len, cap - len - 1)) > 0) {
            len += (size_t)n;
            if (len + 1 >= cap) {
                if (cap >= 65536) {
                    break;
                }
                cap *= 2;
                char *next = realloc(buf, cap);
                if (!next) {
                    break;
                }
                buf = next;
            }
        }
        buf[len] = '\0';
    }
    close(pipefd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(buf);
        return NULL;
    }
    return buf;
}

static int chown_tree_safe_fd(int dirfd, uid_t uid, gid_t gid, int depth) {
    if (depth > 32) {
        errno = ELOOP;
        return -1;
    }
    struct stat dir_st;
    if (fstat(dirfd, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    if ((dir_st.st_uid != uid || dir_st.st_gid != gid) && fchown(dirfd, uid, gid) != 0) {
        return -1;
    }
    int list_fd = dup(dirfd);
    if (list_fd < 0) {
        return -1;
    }
    DIR *d = fdopendir(list_fd);
    if (!d) {
        close(list_fd);
        return -1;
    }
    rewinddir(d);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        struct stat st;
        if (fstatat(dirfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            closedir(d);
            return -1;
        }
        if (S_ISLNK(st.st_mode)) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            int sub_fd = openat(dirfd, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub_fd < 0) {
                closedir(d);
                return -1;
            }
            int rc = chown_tree_safe_fd(sub_fd, uid, gid, depth + 1);
            close(sub_fd);
            if (rc != 0) {
                closedir(d);
                return -1;
            }
        } else {
            if (st.st_nlink > 1) {
                fprintf(stderr, "launch: refusing hard-linked file in save dir: %s\n", de->d_name);
                errno = EPERM;
                closedir(d);
                return -1;
            }
            if (st.st_uid != uid || st.st_gid != gid) {
                if (fchownat(dirfd, de->d_name, uid, gid, AT_SYMLINK_NOFOLLOW) != 0) {
                    closedir(d);
                    return -1;
                }
            }
        }
    }
    closedir(d);
    return 0;
}

static int chown_save_nobody(const char *save_mount) {
    int save_fd = open(save_mount, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (save_fd < 0) {
        return -1;
    }
    int rc = chown_tree_safe_fd(save_fd, 65534, 65534, 0);
    close(save_fd);
    return rc;
}

static int is_id_mapped(const char *map_path, unsigned long target_id) {
    FILE *f = fopen(map_path, "re");
    if (!f) {
        return 0;
    }
    unsigned long inside = 0, outside = 0, len = 0;
    int mapped = 0;
    while (fscanf(f, "%lu %lu %lu", &inside, &outside, &len) == 3) {
        if (target_id >= inside && len > 0 && (target_id - inside) < len) {
            mapped = 1;
            break;
        }
    }
    fclose(f);
    return mapped;
}

static int can_switch_to_nobody(void) {
    if (geteuid() != 0) {
        return 0;
    }
    if (!is_id_mapped("/proc/self/uid_map", 65534) || !is_id_mapped("/proc/self/gid_map", 65534)) {
        return 0;
    }
    FILE *f = fopen("/proc/self/setgroups", "re");
    if (f) {
        char buf[32] = "";
        int denied = (fgets(buf, sizeof(buf), f) != NULL && strncmp(buf, "deny", 4) == 0);
        fclose(f);
        if (denied) {
            return 0;
        }
    }
    return 1;
}

static void add_dev_group(gid_t gid, gid_t *groups, size_t *n_groups, size_t max_groups) {
    if (gid == 0) {
        return;
    }
    for (size_t i = 0; i < *n_groups; i++) {
        if (groups[i] == gid) {
            return;
        }
    }
    if (*n_groups < max_groups) {
        groups[(*n_groups)++] = gid;
    }
}

static void collect_dev_groups(const char *dir, gid_t *groups, size_t *n_groups, size_t max_groups) {
    DIR *d = opendir(dir);
    if (!d) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        char p[PATH_MAX + 128];
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISCHR(st.st_mode) && st.st_gid != 0) {
            add_dev_group(st.st_gid, groups, n_groups, max_groups);
        }
    }
    closedir(d);
}

static void collect_sock_group(const char *path, gid_t *groups, size_t *n_groups, size_t max_groups) {
    struct stat st;
    if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode) && st.st_gid != 0) {
        add_dev_group(st.st_gid, groups, n_groups, max_groups);
    }
}

static int wait_child_forwarding(pid_t pid) {
    g_child_pid = pid;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return 1;
        }
    }
    g_child_pid = -1;
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
}

static void drain_fd(int fd) {
    char buf[64];
    while (read(fd, buf, sizeof(buf)) > 0) {}
}

static int exit_code_from_wait_status(int status) {
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
}

static int wait_init_monitoring(pid_t app_pid, int death_read_fd, int wake_read_fd) {
    int shutting_down = 0;
    int shutdown_sig = 0;
    long long kill_deadline_ms = 0;

    for (;;) {
        drain_fd(wake_read_fd);

        int status = 0;
        pid_t wp = waitpid(app_pid, &status, WNOHANG);
        if (wp == app_pid) {
            return shutting_down ? (128 + shutdown_sig) : exit_code_from_wait_status(status);
        }
        if (wp < 0 && errno != EINTR) {
            return shutting_down ? (128 + shutdown_sig) : 1;
        }

        if (!shutting_down) {
            int pdead = parent_pipe_closed(death_read_fd);
            int sig = g_pid1_term_sig;
            if (pdead || sig != 0) {
                shutting_down = 1;
                shutdown_sig = (sig != 0) ? sig : SIGTERM;
                kill(app_pid, shutdown_sig);
                kill_deadline_ms = monotonic_ms() + 2000LL;
                continue;
            }
        } else {
            long long now = monotonic_ms();
            if (now >= kill_deadline_ms) {
                kill(app_pid, SIGKILL);
                kill(-1, SIGKILL);
                while (waitpid(app_pid, &status, 0) < 0 && errno == EINTR) {}
                return 128 + shutdown_sig;
            }
        }

        struct pollfd pfds[2];
        pfds[0].fd = wake_read_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = death_read_fd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        int timeout_ms = -1;
        nfds_t nfds = shutting_down ? 1 : 2;
        if (shutting_down) {
            long long rem = kill_deadline_ms - monotonic_ms();
            timeout_ms = (rem > 0) ? (int)rem : 0;
        }
        int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0 && errno != EINTR) {
            kill(app_pid, SIGKILL);
            return 128 + (shutdown_sig ? shutdown_sig : SIGTERM);
        }
    }
}

static int drop_all_capabilities(void) {
    /* Drop every capability from the bounding set while still privileged in the namespace. */
    for (int cap = 0; cap < 128; cap++) {
        int present = prctl(PR_CAPBSET_READ, (unsigned long)cap, 0, 0, 0);
        if (present < 0) {
            break;
        }
        if (present == 1) {
            if (prctl(PR_CAPBSET_DROP, (unsigned long)cap, 0, 0, 0) != 0 &&
                errno != EINVAL && errno != EPERM) {
                return -1;
            }
        }
    }
#ifdef PR_CAP_AMBIENT
    (void)prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
#endif
    struct __user_cap_header_struct hdr;
    struct __user_cap_data_struct data[2];
    memset(&hdr, 0, sizeof(hdr));
    memset(data, 0, sizeof(data));
    hdr.version = _LINUX_CAPABILITY_VERSION_3;
    hdr.pid = 0;
    if (syscall(SYS_capset, &hdr, data) != 0) {
        return -1;
    }
    return 0;
}

static int proc_caps_all_zero(void) {
    FILE *f = fopen("/proc/self/status", "re");
    if (!f) {
        return 0;
    }
    int seen_eff = 0, seen_prm = 0, seen_inh = 0, ok = 1;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        const char *val = NULL;
        if (strncmp(line, "CapEff:\t", 8) == 0) {
            seen_eff = 1;
            val = line + 8;
        } else if (strncmp(line, "CapPrm:\t", 8) == 0) {
            seen_prm = 1;
            val = line + 8;
        } else if (strncmp(line, "CapInh:\t", 8) == 0) {
            seen_inh = 1;
            val = line + 8;
        }
        if (val) {
            for (const char *q = val; *q && *q != '\n' && *q != '\r'; q++) {
                if (*q != '0') {
                    ok = 0;
                    break;
                }
            }
        }
    }
    fclose(f);
    return ok && seen_eff && seen_prm && seen_inh;
}

static void usage(FILE *out) {
    fprintf(out,
        "Usage: launch run --dir=<app_dir> --entry=<relpath> --save=<save_dir> [-- <openbor args...>]\n"
        "       launch --help | --version\n");
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        usage(stdout);
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0) {
        printf("io.gizlet.runtime-openbor 0.1.0\n");
        return 0;
    }
    if (strcmp(argv[1], "run") != 0) {
        fprintf(stderr, "launch: unknown command '%s' (expected 'run')\n", argv[1]);
        usage(stderr);
        return 2;
    }

    const char *dir_arg = getenv("GIZLET_APP_DIR");
    if (!dir_arg || !dir_arg[0]) dir_arg = getenv("GIZLET_PAYLOAD_ROOT");
    const char *entry_arg = getenv("GIZLET_ENTRY");
    const char *save_arg = getenv("GIZLET_SAVE_DIR");
    int extra_idx = argc;

    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(a, "--") == 0) {
            extra_idx = i + 1;
            break;
        } else if (strncmp(a, "--dir=", 6) == 0) {
            dir_arg = a + 6;
        } else if (strcmp(a, "--dir") == 0 && i + 1 < argc) {
            dir_arg = argv[++i];
        } else if (strncmp(a, "--entry=", 8) == 0) {
            entry_arg = a + 8;
        } else if (strcmp(a, "--entry") == 0 && i + 1 < argc) {
            entry_arg = argv[++i];
        } else if (strncmp(a, "--save=", 7) == 0) {
            save_arg = a + 7;
        } else if (strcmp(a, "--save") == 0 && i + 1 < argc) {
            save_arg = argv[++i];
        } else {
            fprintf(stderr, "launch: unknown option '%s'\n", a);
            usage(stderr);
            return 2;
        }
    }

    if (!dir_arg || !dir_arg[0] || !entry_arg || !entry_arg[0] || !save_arg || !save_arg[0]) {
        fprintf(stderr, "launch: --dir, --entry, and --save are required\n");
        usage(stderr);
        return 2;
    }
    if (!openbor_valid_rel_entry(entry_arg)) {
        fprintf(stderr, "launch: invalid relative --entry '%s'\n", entry_arg);
        return 2;
    }

    char dir_real[PATH_MAX];
    if (!realpath(dir_arg, dir_real)) {
        perror("launch: --dir");
        return 1;
    }
    char entry_host[PATH_MAX + 512];
    int entry_n = snprintf(entry_host, sizeof(entry_host), "%s/%s", dir_real, entry_arg);
    if (entry_n < 0 || (size_t)entry_n >= sizeof(entry_host)) {
        fprintf(stderr, "launch: game entry path too long\n");
        return 1;
    }
    struct stat entry_st;
    if (stat(entry_host, &entry_st) != 0) {
        perror("launch: game entry");
        return 1;
    }
    if (!S_ISREG(entry_st.st_mode) && !S_ISDIR(entry_st.st_mode)) {
        fprintf(stderr, "launch: --entry must be a regular .pak file or directory\n");
        return 1;
    }

    if (mkdir_p(save_arg, 0755) != 0) {
        perror("launch: --save");
        return 1;
    }
    char save_real[PATH_MAX];
    if (!realpath(save_arg, save_real)) {
        perror("launch: realpath --save");
        return 1;
    }

    const char *runtime1_env = getenv("GIZLET_RUNTIME_1");
    if (!runtime1_env || !runtime1_env[0]) {
        runtime1_env = "/data/device/runtime/1";
    }
    char runtime1_real[PATH_MAX];
    if (!realpath(runtime1_env, runtime1_real)) {
        fprintf(stderr, "launch: Runtime 1 not found at '%s'\n", runtime1_env);
        return 1;
    }
    char ld_check[PATH_MAX + 64];
    snprintf(ld_check, sizeof(ld_check), "%s/lib/ld-linux-aarch64.so.1", runtime1_real);
    if (access(ld_check, R_OK | X_OK) != 0) {
        fprintf(stderr, "launch: Runtime 1 loader missing at '%s'\n", ld_check);
        return 1;
    }

    uid_t orig_uid = geteuid();
    gid_t orig_gid = getegid();
    int is_root = (orig_uid == 0);
    int drop_nobody = can_switch_to_nobody();

    const char *runner_root_env = getenv("GIZLET_RUNNER_ROOT");
    char runner_root_real[PATH_MAX] = "";
    char sqfs_real[PATH_MAX] = "";
    int use_loop = 0;

    if (runner_root_env && runner_root_env[0]) {
        if (!realpath(runner_root_env, runner_root_real)) {
            perror("launch: GIZLET_RUNNER_ROOT");
            return 1;
        }
    } else {
        if (!is_root) {
            fprintf(stderr, "launch: GIZLET_RUNNER_ROOT must be set when running without root\n");
            return 1;
        }
        const char *sqfs_override = getenv("GIZLET_RUNTIME_SQFS");
        if (sqfs_override && sqfs_override[0]) {
            if (!realpath(sqfs_override, sqfs_real)) {
                perror("launch: GIZLET_RUNTIME_SQFS");
                return 1;
            }
        } else {
            char self_exe[PATH_MAX];
            ssize_t slen = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1);
            if (slen <= 0) {
                perror("launch: readlink /proc/self/exe");
                return 1;
            }
            self_exe[slen] = '\0';
            char exe_copy[PATH_MAX];
            snprintf(exe_copy, sizeof(exe_copy), "%s", self_exe);
            char *exe_dir = dirname(exe_copy);
            char cand1[PATH_MAX + 64], cand2[PATH_MAX + 64];
            snprintf(cand1, sizeof(cand1), "%s/runtime.sqfs", exe_dir);
            snprintf(cand2, sizeof(cand2), "%s/../runtime.sqfs", exe_dir);
            if (!realpath(cand1, sqfs_real) && !realpath(cand2, sqfs_real)) {
                fprintf(stderr, "launch: cannot locate runtime.sqfs next to binary or parent\n");
                return 1;
            }
        }
        use_loop = 1;
    }

    /* Capture host-side input mapping & env before entering private namespaces. */
    char *input_sh = run_gizlet_input_resolve();
    const char *sdl_vdrv = getenv("SDL_VIDEODRIVER");
    const char *sdl_adrv = getenv("SDL_AUDIODRIVER");
    const char *sdl_gc = getenv("SDL_GAMECONTROLLERCONFIG");
    const char *dry_run_env = getenv("GIZLET_OPENBOR_DRY_RUN");

    gid_t dev_groups[32];
    size_t n_dev_groups = 0;
    dev_groups[n_dev_groups++] = 65534;
    if (drop_nobody) {
        collect_dev_groups("/dev/dri", dev_groups, &n_dev_groups, 32);
        collect_dev_groups("/dev/input", dev_groups, &n_dev_groups, 32);
        collect_dev_groups("/dev/snd", dev_groups, &n_dev_groups, 32);
        collect_sock_group("/run/pipewire/pipewire-0", dev_groups, &n_dev_groups, 32);
    }

    char stage_base[PATH_MAX] = "";
    const char *stage_cands[4] = {
        getenv("XDG_RUNTIME_DIR"),
        getenv("TMPDIR"),
        "/tmp",
        "/var/tmp",
    };
    size_t save_len = strlen(save_real);
    size_t dir_len = strlen(dir_real);
    for (size_t i = 0; i < 4; i++) {
        const char *cand = stage_cands[i];
        struct stat st;
        if (!cand || !cand[0] || stat(cand, &st) != 0 || !S_ISDIR(st.st_mode) ||
            access(cand, W_OK | X_OK) != 0) {
            continue;
        }
        char resolved_base[PATH_MAX];
        if (!realpath(cand, resolved_base)) {
            continue;
        }
        int in_save = (strcmp(resolved_base, save_real) == 0 ||
                       (strncmp(resolved_base, save_real, save_len) == 0 && resolved_base[save_len] == '/'));
        int in_dir = (strcmp(resolved_base, dir_real) == 0 ||
                      (strncmp(resolved_base, dir_real, dir_len) == 0 && resolved_base[dir_len] == '/'));
        if (in_save || in_dir || strlen(resolved_base) >= PATH_MAX - 128) {
            continue;
        }
        snprintf(stage_base, sizeof(stage_base), "%s", resolved_base);
        break;
    }
    if (!stage_base[0]) {
        fprintf(stderr, "launch: cannot find writable staging directory outside --save/--dir\n");
        free(input_sh);
        return 1;
    }
    char stage_tmpl[PATH_MAX + 32];
    int tmpl_n = snprintf(stage_tmpl, sizeof(stage_tmpl), "%s/.openbor-launch-XXXXXX", stage_base);
    if (tmpl_n < 0 || (size_t)tmpl_n >= sizeof(stage_tmpl)) {
        fprintf(stderr, "launch: staging directory path too long\n");
        free(input_sh);
        return 1;
    }
    char *stage = mkdtemp(stage_tmpl);
    if (!stage) {
        perror("launch: mkdtemp");
        free(input_sh);
        return 1;
    }

    int in_userns = (!is_root) || is_in_user_namespace();
    int ns_flags = CLONE_NEWPID;
    if (!is_root) {
        ns_flags |= CLONE_NEWUSER;
    }
    if (unshare(ns_flags) != 0) {
        perror("launch: unshare");
        rmdir(stage);
        free(input_sh);
        return 1;
    }
    if (!is_root && setup_userns_maps(orig_uid, orig_gid) != 0) {
        rmdir(stage);
        free(input_sh);
        return 1;
    }

    int death_pipe[2];
    if (pipe2(death_pipe, O_CLOEXEC) != 0) {
        perror("launch: pipe2 death");
        rmdir(stage);
        free(input_sh);
        return 1;
    }

    install_signal_forwarders();
    set_term_signals_blocked(1, NULL);

    pid_t pid1 = fork();
    if (pid1 < 0) {
        perror("launch: fork pid1");
        set_term_signals_blocked(0, NULL);
        close(death_pipe[0]);
        close(death_pipe[1]);
        rmdir(stage);
        free(input_sh);
        return 1;
    }

    if (pid1 > 0) {
        close(death_pipe[0]);
        g_child_pid = pid1;
        set_term_signals_blocked(0, NULL);
        int rc = wait_child_forwarding(pid1);
        close(death_pipe[1]);
        rmdir(stage);
        free(input_sh);
        return rc;
    }

    close(death_pipe[1]);
    g_child_pid = -1;

    int wake_pipe[2];
    if (pipe2(wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        perror("launch: pipe2 wake");
        return 1;
    }
    g_wake_write_fd = wake_pipe[1];
    install_pid1_handlers();
    prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);
    set_term_signals_blocked(0, NULL);
    if (parent_pipe_closed(death_pipe[0]) || g_pid1_term_sig != 0) {
        return 143;
    }

    /* Isolate the mount namespace inside pid1 so the outer monitor retains host / to rmdir(stage). */
    if (unshare(CLONE_NEWNS) != 0) {
        perror("launch: unshare CLONE_NEWNS");
        return 1;
    }
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
        perror("launch: MS_PRIVATE /");
        return 1;
    }
    if (mount("tmpfs", stage, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") != 0) {
        perror("launch: mount stage tmpfs");
        return 1;
    }
    char root_dir[PATH_MAX + 48];
    int root_n = snprintf(root_dir, sizeof(root_dir), "%s/root", stage);
    if (root_n < 0 || (size_t)root_n >= sizeof(root_dir)) {
        fprintf(stderr, "launch: container root path too long\n");
        return 1;
    }
    if (mkdir(root_dir, 0755) != 0) {
        perror("launch: mkdir root");
        return 1;
    }

    if (use_loop) {
        if (mount_squashfs_loop(sqfs_real, root_dir) != 0) {
            return 1;
        }
    } else {
        if (bind_ro_recursive(runner_root_real, root_dir, 0, in_userns, 0) != 0) {
            perror("launch: bind runner root");
            return 1;
        }
    }

    char p[PATH_MAX + 128];
    snprintf(p, sizeof(p), "%s/dev", root_dir);
    if (mount("tmpfs", p, "tmpfs", MS_NOSUID, "mode=0755") != 0) { perror("mount dev"); return 1; }
    snprintf(p, sizeof(p), "%s/tmp", root_dir);
    if (mount("tmpfs", p, "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777") != 0) { perror("mount tmp"); return 1; }
    snprintf(p, sizeof(p), "%s/run", root_dir);
    if (mount("tmpfs", p, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") != 0) { perror("mount run"); return 1; }
    snprintf(p, sizeof(p), "%s/lib", root_dir);
    if (mount("tmpfs", p, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") != 0) { perror("mount lib"); return 1; }

    snprintf(p, sizeof(p), "%s/proc", root_dir);
    if (mount("proc", p, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) != 0) {
        if (mount("/proc", p, NULL, MS_BIND | MS_REC, NULL) != 0) {
            perror("mount proc");
            return 1;
        }
    }

    snprintf(p, sizeof(p), "%s/sys", root_dir);
    if (access("/sys", F_OK) == 0 && bind_ro_recursive("/sys", p, MS_NOSUID | MS_NODEV | MS_NOEXEC, in_userns, 1) != 0) {
        /* Proceed if sysfs cannot be bound in a restricted container. */
    }

    const char *devs[] = {"null", "zero", "random", "urandom", "full", "tty"};
    for (size_t i = 0; i < sizeof(devs) / sizeof(devs[0]); i++) {
        char src_dev[64];
        snprintf(src_dev, sizeof(src_dev), "/dev/%s", devs[i]);
        if (access(src_dev, F_OK) != 0) continue;
        snprintf(p, sizeof(p), "%s/dev/%s", root_dir, devs[i]);
        touch_file(p, 0666);
        mount(src_dev, p, NULL, MS_BIND, NULL);
    }
    snprintf(p, sizeof(p), "%s/dev/shm", root_dir);
    mkdir(p, 01777);
    snprintf(p, sizeof(p), "%s/dev/fd", root_dir);
    symlink("/proc/self/fd", p);

    const char *hw_dirs[] = {"/dev/dri", "/dev/input", "/dev/snd", "/run/udev"};
    for (size_t i = 0; i < sizeof(hw_dirs) / sizeof(hw_dirs[0]); i++) {
        struct stat st;
        if (stat(hw_dirs[i], &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        snprintf(p, sizeof(p), "%s%s", root_dir, hw_dirs[i]);
        mkdir_p(p, 0755);
        if (mount(hw_dirs[i], p, NULL, MS_BIND | MS_REC, NULL) == 0) {
            unsigned long locked = 0;
            int ro = 0;
            locked = parse_mount_flags_for(p, &ro);
            mount(NULL, p, NULL, MS_REMOUNT | MS_BIND | (ro ? MS_RDONLY : 0UL) | locked | MS_NOSUID | MS_NOEXEC, NULL);
        }
    }

    {
        struct stat pw_st;
        if (stat("/run/pipewire", &pw_st) == 0 && S_ISDIR(pw_st.st_mode)) {
            int pn = snprintf(p, sizeof(p), "%s/run/pipewire", root_dir);
            if (pn < 0 || (size_t)pn >= sizeof(p)) {
                fprintf(stderr, "launch: /run/pipewire target path too long\n");
                return 1;
            }
            if (mkdir_p(p, 0755) != 0) {
                perror("launch: mkdir /run/pipewire");
                return 1;
            }
            if (bind_ro_recursive("/run/pipewire", p,
                                  MS_NOSUID | MS_NODEV | MS_NOEXEC,
                                  in_userns, 1) != 0) {
                int saved_errno = errno;
                umount2(p, MNT_DETACH);
                rmdir(p);
                if (!in_userns && saved_errno != ENOENT) {
                    errno = saved_errno;
                    perror("launch: bind /run/pipewire");
                    return 1;
                }
            }
        }
    }

    /* Bind Runtime 1 and map /lib/ld-linux-aarch64.so.1 -> Runtime 1 loader. */
    char rt1_dst[PATH_MAX + 96];
    snprintf(rt1_dst, sizeof(rt1_dst), "%s/data/device/runtime/1", root_dir);
    if (bind_ro_recursive(runtime1_real, rt1_dst, 0, in_userns, 0) != 0) {
        perror("launch: bind Runtime 1");
        return 1;
    }
    char ld_src[PATH_MAX + 128], ld_dst[PATH_MAX + 96];
    snprintf(ld_src, sizeof(ld_src), "%s/data/device/runtime/1/lib/ld-linux-aarch64.so.1", root_dir);
    snprintf(ld_dst, sizeof(ld_dst), "%s/lib/ld-linux-aarch64.so.1", root_dir);
    if (touch_file(ld_dst, 0755) != 0 || mount(ld_src, ld_dst, NULL, MS_BIND, NULL) != 0) {
        perror("launch: bind ld-linux-aarch64.so.1");
        return 1;
    }
    char lib_arch_dst[PATH_MAX + 96];
    snprintf(lib_arch_dst, sizeof(lib_arch_dst), "%s/lib/aarch64-linux-gnu", root_dir);
    symlink("/data/device/runtime/1/lib", lib_arch_dst);

    if (access("/etc/asound.conf", R_OK) == 0) {
        snprintf(p, sizeof(p), "%s/etc/asound.conf", root_dir);
        mount("/etc/asound.conf", p, NULL, MS_BIND | MS_RDONLY, NULL);
    }

    /* Bind --dir read-only at /game and --save read-write at /save. */
    char game_dst[PATH_MAX + 64];
    snprintf(game_dst, sizeof(game_dst), "%s/game", root_dir);
    if (bind_ro_recursive(dir_real, game_dst, MS_NOSUID | MS_NODEV, in_userns, 0) != 0) {
        perror("launch: bind --dir read-only");
        return 1;
    }
    char save_dst[PATH_MAX + 64];
    snprintf(save_dst, sizeof(save_dst), "%s/save", root_dir);
    if (mount(save_real, save_dst, NULL, MS_BIND | MS_REC, NULL) != 0) {
        perror("launch: bind --save");
        return 1;
    }

    if (chdir(root_dir) != 0 || syscall(SYS_pivot_root, ".", ".") != 0 || umount2(".", MNT_DETACH) != 0) {
        perror("launch: pivot_root");
        return 1;
    }
    if (parent_pipe_closed(death_pipe[0]) || g_pid1_term_sig != 0) {
        return 143;
    }

    /* Fork app child so PID 1 handles SIGTERM/SIGINT and outer launcher death cleanly. */
    set_term_signals_blocked(1, NULL);
    pid_t app_pid = fork();
    if (app_pid < 0) {
        perror("launch: fork app");
        return 1;
    }
    if (app_pid > 0) {
        set_term_signals_blocked(0, NULL);
        return wait_init_monitoring(app_pid, death_pipe[0], wake_pipe[0]);
    }

    close(death_pipe[0]);
    close(wake_pipe[0]);
    close(wake_pipe[1]);
    g_wake_write_fd = -1;
    reset_signal_handlers();
    set_term_signals_blocked(0, NULL);
    prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);

    if (drop_nobody) {
        if (chown_save_nobody("/save") != 0) {
            perror("launch: chown /save");
            _exit(1);
        }
        if (setgroups(n_dev_groups, dev_groups) != 0) {
            perror("launch: setgroups");
            _exit(1);
        }
        if (setgid(65534) != 0 || setuid(65534) != 0) {
            perror("launch: drop privileges");
            _exit(1);
        }
    }
    if (drop_all_capabilities() != 0) {
        perror("launch: drop capabilities");
        _exit(1);
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        perror("launch: PR_SET_NO_NEW_PRIVS");
        _exit(1);
    }

    /* Prepare isolated /save/work with Paks/, Saves/, ScreenShots/, Logs/. */
    char pak_arg[PATH_MAX];
    if (openbor_prepare_workspace("/save", "/game", entry_arg, pak_arg, sizeof(pak_arg)) != 0) {
        perror("launch: prepare OpenBOR workspace");
        _exit(1);
    }
    if (chdir("/save/work") != 0) {
        perror("launch: chdir /save/work");
        _exit(1);
    }

    int extra_count = (extra_idx < argc) ? (argc - extra_idx) : 0;
    char **child_argv = calloc((size_t)(3 + extra_count), sizeof(char *));
    if (!child_argv) _exit(1);
    int ai = 0;
    child_argv[ai++] = "/usr/lib/openbor/OpenBOR";
    if (pak_arg[0]) {
        child_argv[ai++] = pak_arg;
    }
    for (int i = extra_idx; i < argc; i++) {
        child_argv[ai++] = argv[i];
    }
    child_argv[ai] = NULL;

    char *env_vdrv = NULL;
    char *env_adrv = NULL;
    char *env_gc = NULL;
    if (asprintf(&env_vdrv, "SDL_VIDEODRIVER=%s", (sdl_vdrv && sdl_vdrv[0]) ? sdl_vdrv : "kmsdrm") < 0) _exit(1);
    if (asprintf(&env_adrv, "SDL_AUDIODRIVER=%s", (sdl_adrv && sdl_adrv[0]) ? sdl_adrv : "alsa") < 0) _exit(1);

    if (sdl_gc && sdl_gc[0]) {
        if (asprintf(&env_gc, "SDL_GAMECONTROLLERCONFIG=%s", sdl_gc) < 0) _exit(1);
    } else {
        struct openbor_input_cfg parsed_cfg;
        openbor_parse_input_sh(input_sh, &parsed_cfg);
        char gc_buf[1024];
        if (openbor_build_sdl_gamecontrollerconfig(&parsed_cfg, gc_buf, sizeof(gc_buf)) == 0) {
            if (asprintf(&env_gc, "SDL_GAMECONTROLLERCONFIG=%s", gc_buf) < 0) _exit(1);
        }
    }

    char *child_env[36];
    int ei = 0;
    child_env[ei++] = "PATH=/usr/lib/openbor:/usr/bin:/bin";
    child_env[ei++] = "HOME=/save";
    child_env[ei++] = "XDG_CONFIG_HOME=/save/config";
    child_env[ei++] = "XDG_DATA_HOME=/save/data";
    child_env[ei++] = "XDG_RUNTIME_DIR=/tmp";
    child_env[ei++] = "LANG=C.UTF-8";
    child_env[ei++] = "LD_LIBRARY_PATH=/data/device/runtime/1/lib";
    child_env[ei++] = env_vdrv;
    child_env[ei++] = env_adrv;
    child_env[ei++] = "ALSA_CONFIG_DIR=/data/device/runtime/1/share/alsa";
    child_env[ei++] = "ALSA_CONFIG_PATH=/data/device/runtime/1/share/alsa/alsa.conf";
    child_env[ei++] = "ALSA_PLUGIN_DIR=/data/device/runtime/1/lib/alsa-lib";
    child_env[ei++] = "PIPEWIRE_RUNTIME_DIR=/run/pipewire";
    child_env[ei++] = "PIPEWIRE_CONFIG_DIR=/data/device/runtime/1/share/pipewire";
    child_env[ei++] = "PIPEWIRE_MODULE_DIR=/data/device/runtime/1/lib/pipewire-0.3";
    child_env[ei++] = "SPA_PLUGIN_DIR=/data/device/runtime/1/lib/spa-0.2";
    child_env[ei++] = "LIBGL_DRIVERS_PATH=/data/device/runtime/1/lib/dri";
    child_env[ei++] = "GBM_BACKENDS_PATH=/data/device/runtime/1/lib/gbm";
    child_env[ei++] = "__EGL_VENDOR_LIBRARY_DIRS=/data/device/runtime/1/share/glvnd/egl_vendor.d";
    if (env_gc) {
        child_env[ei++] = env_gc;
    }
    child_env[ei] = NULL;

    if (dry_run_env && strcmp(dry_run_env, "1") == 0) {
        char cwd_buf[PATH_MAX] = "";
        if (!getcwd(cwd_buf, sizeof(cwd_buf))) {
            snprintf(cwd_buf, sizeof(cwd_buf), "?");
        }
        char game_entry_path[PATH_MAX + 512];
        snprintf(game_entry_path, sizeof(game_entry_path), "/game/%s", entry_arg);
        struct statvfs sv;
        int game_ro = (statvfs(game_entry_path, &sv) == 0 && (sv.f_flag & ST_RDONLY) != 0) ? 1 : 0;
        int caps_zero = proc_caps_all_zero();
        int remount_denied = (mount(NULL, "/game", NULL, MS_REMOUNT | MS_BIND, NULL) != 0 &&
                              (errno == EPERM || errno == EACCES)) ? 1 : 0;
        printf("DRY_RUN root=/ save=/save cwd=%s pak=%s ld_ok=%d rt1_ok=%d game_ro=%d caps_zero=%d remount_denied=%d\n",
               cwd_buf,
               pak_arg[0] ? pak_arg : "(menu)",
               access("/lib/ld-linux-aarch64.so.1", X_OK) == 0 ? 1 : 0,
               access("/data/device/runtime/1/lib/libc.so.6", R_OK) == 0 ? 1 : 0,
               game_ro,
               caps_zero,
               remount_denied);
        fflush(stdout);
        _exit(0);
    }
    if (dry_run_env && strcmp(dry_run_env, "env") == 0) {
        struct stat pw_st;
        struct stat sock_st;
        int pw_dir = (stat("/run/pipewire", &pw_st) == 0 && S_ISDIR(pw_st.st_mode)) ? 1 : 0;
        int pw_sock = (stat("/run/pipewire/pipewire-0", &sock_st) == 0 && S_ISSOCK(sock_st.st_mode)) ? 1 : 0;
        int pw_ro_flags = 0;
        if (pw_dir) {
            struct statvfs psv;
            if (statvfs("/run/pipewire", &psv) == 0 &&
                (psv.f_flag & ST_RDONLY) != 0 &&
                (psv.f_flag & ST_NOSUID) != 0 &&
                (psv.f_flag & ST_NODEV) != 0 &&
                (psv.f_flag & ST_NOEXEC) != 0) {
                pw_ro_flags = 1;
            }
        }
        printf("PW_DIR=%d\nPW_SOCK=%d\nPW_RO_FLAGS=%d\n", pw_dir, pw_sock, pw_ro_flags);
        gid_t supp[64];
        int ng = getgroups(64, supp);
        printf("GROUPS=");
        for (int i = 0; i < ng; i++) {
            printf("%s%u", i ? "," : "", (unsigned)supp[i]);
        }
        printf("\n");
        for (int i = 0; child_env[i]; i++) {
            printf("ENV %s\n", child_env[i]);
        }
        fflush(stdout);
        _exit(0);
    }
    if (dry_run_env && strcmp(dry_run_env, "sleep") == 0) {
        int lock_fd = open("/save/.sleep.lock", O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
        if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            perror("launch: flock /save/.sleep.lock");
            _exit(1);
        }
        printf("SLEEPING pid=%d\n", (int)getpid());
        fflush(stdout);
        for (;;) {
            pause();
        }
    }

    execve("/usr/lib/openbor/OpenBOR", child_argv, child_env);
    perror("launch: execve OpenBOR");
    _exit(127);
}
