#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "openbor_cfg.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) {
        n = dst_sz - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int has_pak_suffix(const char *name) {
    size_t len = strlen(name);
    if (len < 4) {
        return 0;
    }
    const char *ext = name + len - 4;
    return ext[0] == '.' &&
           tolower((unsigned char)ext[1]) == 'p' &&
           tolower((unsigned char)ext[2]) == 'a' &&
           tolower((unsigned char)ext[3]) == 'k';
}

int openbor_valid_rel_entry(const char *entry) {
    if (!entry || !entry[0] || entry[0] == '/') {
        return 0;
    }
    size_t total_len = strlen(entry);
    if (total_len > 512 || entry[total_len - 1] == '/') {
        return 0;
    }
    for (size_t i = 0; i < total_len; i++) {
        unsigned char c = (unsigned char)entry[i];
        if (c < 0x20 || c == 0x7f || c == '\\') {
            return 0;
        }
    }
    const char *p = entry;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t comp_len = slash ? (size_t)(slash - p) : strlen(p);
        if (comp_len == 0) {
            return 0;
        }
        if ((comp_len == 1 && p[0] == '.') ||
            (comp_len == 2 && p[0] == '.' && p[1] == '.')) {
            return 0;
        }
        if (!slash) {
            break;
        }
        p = slash + 1;
    }
    return 1;
}

static int safe_open_dir_root(const char *path) {
    if (!path || !path[0]) {
        errno = EINVAL;
        return -1;
    }
    char clean[PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof(clean)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(clean, path, len + 1);
    while (len > 1 && clean[len - 1] == '/') {
        clean[--len] = '\0';
    }
    return open(clean, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

static int safe_mkdir_open_at(int parent_fd, const char *name) {
    if (!name || !name[0] || strchr(name, '/') != NULL ||
        strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        errno = EINVAL;
        return -1;
    }
    if (mkdirat(parent_fd, name, 0755) != 0 && errno != EEXIST) {
        return -1;
    }
    return openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

static int ensure_symlink_at(int dirfd, const char *name, const char *target) {
    struct stat st;
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISLNK(st.st_mode)) {
            errno = ELOOP;
            return -1;
        }
        char existing[PATH_MAX];
        ssize_t r = readlinkat(dirfd, name, existing, sizeof(existing) - 1);
        if (r >= 0) {
            existing[r] = '\0';
            if (strcmp(existing, target) == 0) {
                return 0;
            }
        }
        if (unlinkat(dirfd, name, 0) != 0) {
            return -1;
        }
    } else if (errno != ENOENT) {
        return -1;
    }
    return symlinkat(target, dirfd, name);
}

static int clear_paks_symlinks(int paks_fd) {
    int list_fd = dup(paks_fd);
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
        if (fstatat(paks_fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            closedir(d);
            return -1;
        }
        if (!S_ISLNK(st.st_mode)) {
            closedir(d);
            errno = EPERM;
            return -1;
        }
        if (unlinkat(paks_fd, de->d_name, 0) != 0) {
            closedir(d);
            return -1;
        }
    }
    closedir(d);
    return 0;
}

int openbor_prepare_workspace(const char *save_dir,
                              const char *game_root,
                              const char *entry_rel,
                              char *pak_arg_out,
                              size_t pak_arg_sz) {
    if (!save_dir || !game_root || !entry_rel || !pak_arg_out || pak_arg_sz < 16) {
        errno = EINVAL;
        return -1;
    }
    if (!openbor_valid_rel_entry(entry_rel)) {
        errno = EINVAL;
        return -1;
    }
    pak_arg_out[0] = '\0';

    char game_entry[PATH_MAX];
    int gn = snprintf(game_entry, sizeof(game_entry), "%s/%s", game_root, entry_rel);
    if (gn < 0 || (size_t)gn >= sizeof(game_entry)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    struct stat entry_st;
    if (stat(game_entry, &entry_st) != 0) {
        return -1;
    }
    if (!S_ISREG(entry_st.st_mode) && !S_ISDIR(entry_st.st_mode)) {
        errno = EINVAL;
        return -1;
    }

    int save_fd = safe_open_dir_root(save_dir);
    if (save_fd < 0) {
        return -1;
    }

    int saves_fd = -1;
    int shots_fd = -1;
    int logs_fd = -1;
    int work_fd = -1;
    int paks_fd = -1;
    int rc = -1;

    saves_fd = safe_mkdir_open_at(save_fd, "Saves");
    if (saves_fd < 0) goto cleanup;
    shots_fd = safe_mkdir_open_at(save_fd, "ScreenShots");
    if (shots_fd < 0) goto cleanup;
    logs_fd = safe_mkdir_open_at(save_fd, "Logs");
    if (logs_fd < 0) goto cleanup;
    work_fd = safe_mkdir_open_at(save_fd, "work");
    if (work_fd < 0) goto cleanup;
    paks_fd = safe_mkdir_open_at(work_fd, "Paks");
    if (paks_fd < 0) goto cleanup;

    if (ensure_symlink_at(work_fd, "Saves", "../Saves") != 0 ||
        ensure_symlink_at(work_fd, "ScreenShots", "../ScreenShots") != 0 ||
        ensure_symlink_at(work_fd, "Logs", "../Logs") != 0) {
        goto cleanup;
    }

    if (clear_paks_symlinks(paks_fd) != 0) {
        goto cleanup;
    }

    if (S_ISREG(entry_st.st_mode)) {
        const char *base = strrchr(entry_rel, '/');
        base = base ? (base + 1) : entry_rel;
        if (!base[0] || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
            errno = EINVAL;
            goto cleanup;
        }
        char link_name[NAME_MAX + 1];
        int ln;
        if (has_pak_suffix(base)) {
            ln = snprintf(link_name, sizeof(link_name), "%s", base);
        } else {
            ln = snprintf(link_name, sizeof(link_name), "%s.pak", base);
        }
        if (ln < 0 || (size_t)ln >= sizeof(link_name)) {
            errno = ENAMETOOLONG;
            goto cleanup;
        }
        if (symlinkat(game_entry, paks_fd, link_name) != 0) {
            goto cleanup;
        }
        int pn = snprintf(pak_arg_out, pak_arg_sz, "Paks/%s", link_name);
        if (pn < 0 || (size_t)pn >= pak_arg_sz) {
            errno = ENAMETOOLONG;
            goto cleanup;
        }
        rc = 0;
    } else {
        DIR *gd = opendir(game_entry);
        if (!gd) {
            goto cleanup;
        }
        int pak_count = 0;
        char single_pak[NAME_MAX + 1] = "";
        struct dirent *de;
        while ((de = readdir(gd)) != NULL) {
            if (de->d_name[0] == '.' || !has_pak_suffix(de->d_name)) {
                continue;
            }
            char target_pak[PATH_MAX];
            int tn = snprintf(target_pak, sizeof(target_pak), "%s/%s", game_entry, de->d_name);
            if (tn < 0 || (size_t)tn >= sizeof(target_pak)) {
                closedir(gd);
                errno = ENAMETOOLONG;
                goto cleanup;
            }
            struct stat pst;
            if (stat(target_pak, &pst) != 0 || !S_ISREG(pst.st_mode)) {
                continue;
            }
            if (symlinkat(target_pak, paks_fd, de->d_name) != 0) {
                closedir(gd);
                goto cleanup;
            }
            if (pak_count == 0) {
                copy_str(single_pak, sizeof(single_pak), de->d_name);
            }
            pak_count++;
        }
        closedir(gd);
        if (pak_count == 0) {
            errno = ENOENT;
            goto cleanup;
        }
        if (pak_count == 1) {
            int pn = snprintf(pak_arg_out, pak_arg_sz, "Paks/%s", single_pak);
            if (pn < 0 || (size_t)pn >= pak_arg_sz) {
                errno = ENAMETOOLONG;
                goto cleanup;
            }
        } else {
            pak_arg_out[0] = '\0';
        }
        rc = 0;
    }

cleanup:
    if (paks_fd >= 0) close(paks_fd);
    if (work_fd >= 0) close(work_fd);
    if (logs_fd >= 0) close(logs_fd);
    if (shots_fd >= 0) close(shots_fd);
    if (saves_fd >= 0) close(saves_fd);
    close(save_fd);
    return rc;
}
