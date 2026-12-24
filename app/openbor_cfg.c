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

static void trim_ws(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
    }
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

struct btn_entry {
    const char *name;
    int code;
};

/*
 * r36s_Gamepad SDL joystick button indices (matching Gizlet OS kernel driver
 * and runtime-flycast/runtime-retroarch). "guide" (b10 / Fn) is intentionally
 * omitted so Gizlet OS always owns Fn.
 */
static const struct btn_entry k_r36s_gamepad_table[] = {
    {"south", 0},
    {"east", 1},
    {"north", 2},
    {"west", 3},
    {"left_shoulder", 4},
    {"right_shoulder", 5},
    {"left_trigger", 6},
    {"right_trigger", 7},
    {"back", 8},
    {"start", 9},
    {"left_stick", 11},
    {"right_stick", 12},
    {"dpad_up", 13},
    {"dpad_down", 14},
    {"dpad_left", 15},
    {"dpad_right", 16},
};

int openbor_r36s_gamepad_btn(const char *pos) {
    if (!pos || !pos[0]) {
        return -1;
    }
    for (size_t i = 0; i < sizeof(k_r36s_gamepad_table) / sizeof(k_r36s_gamepad_table[0]); i++) {
        if (strcmp(pos, k_r36s_gamepad_table[i].name) == 0) {
            return k_r36s_gamepad_table[i].code;
        }
    }
    return -1;
}

static const char *const k_gamepad_var_suffixes[GIZLET_BTN_COUNT] = {
    "UP", "DOWN", "LEFT", "RIGHT",
    "A", "B", "X", "Y",
    "L1", "R1", "L2", "R2",
    "SELECT", "START", "L3", "R3",
};

static const char *const k_gamepad_defaults[GIZLET_BTN_COUNT] = {
    "dpad_up", "dpad_down", "dpad_left", "dpad_right",
    "east", "south", "north", "west",
    "left_shoulder", "right_shoulder", "left_trigger", "right_trigger",
    "back", "start", "left_stick", "right_stick",
};

static void unquote_sh_value(const char *raw, char *out, size_t out_sz) {
    size_t len = strlen(raw);
    if (len >= 2 && raw[0] == '\'' && raw[len - 1] == '\'') {
        size_t j = 0;
        for (size_t i = 1; i + 1 < len && j + 1 < out_sz; i++) {
            if (raw[i] == '\'' && i + 4 <= len - 1 &&
                raw[i + 1] == '\\' && raw[i + 2] == '\'' && raw[i + 3] == '\'') {
                out[j++] = '\'';
                i += 3;
            } else {
                out[j++] = raw[i];
            }
        }
        out[j] = '\0';
        return;
    }
    if (len >= 2 && raw[0] == '"' && raw[len - 1] == '"') {
        size_t copy_len = len - 2;
        if (copy_len >= out_sz) {
            copy_len = out_sz - 1;
        }
        memcpy(out, raw + 1, copy_len);
        out[copy_len] = '\0';
        return;
    }
    copy_str(out, out_sz, raw);
}

void openbor_parse_input_sh(const char *sh_text, struct openbor_input_cfg *out) {
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < GIZLET_BTN_COUNT; i++) {
        copy_str(out->gamepad[i], OPENBOR_CFG_MAX_STR, k_gamepad_defaults[i]);
    }
    if (!sh_text || !sh_text[0]) {
        return;
    }

    const char *p = sh_text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t line_len = nl ? (size_t)(nl - p) : strlen(p);
        while (line_len > 0 && (p[line_len - 1] == '\r' ||
                                p[line_len - 1] == ' ' ||
                                p[line_len - 1] == '\t')) {
            line_len--;
        }
        if (line_len > 0 && line_len < 2048) {
            char line[2048];
            memcpy(line, p, line_len);
            line[line_len] = '\0';
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                const char *key = line;
                char val[OPENBOR_CFG_MAX_STR];
                unquote_sh_value(eq + 1, val, sizeof(val));

                if (strcmp(key, "GIZLET_SWAP_AB_RESOLVED") == 0) {
                    out->swap_ab = (strcmp(val, "1") == 0) ? 1 : 0;
                } else if (strncmp(key, "GIZLET_GAMEPAD_", 15) == 0) {
                    const char *sfx = key + 15;
                    for (int i = 0; i < GIZLET_BTN_COUNT; i++) {
                        if (strcmp(sfx, k_gamepad_var_suffixes[i]) == 0) {
                            copy_str(out->gamepad[i], OPENBOR_CFG_MAX_STR, val);
                            break;
                        }
                    }
                }
            }
        }
        if (!nl) {
            break;
        }
        p = nl + 1;
    }
}

static int first_code_from_csv(const char *csv) {
    if (!csv || !csv[0]) {
        return -1;
    }
    char copy[OPENBOR_CFG_MAX_STR];
    copy_str(copy, sizeof(copy), csv);
    char *tok = copy;
    while (tok && *tok) {
        char *comma = strchr(tok, ',');
        if (comma) {
            *comma = '\0';
        }
        trim_ws(tok);
        int code = openbor_r36s_gamepad_btn(tok);
        if (code >= 0) {
            return code;
        }
        tok = comma ? (comma + 1) : NULL;
    }
    return -1;
}

int openbor_build_sdl_gamecontrollerconfig(const struct openbor_input_cfg *cfg,
                                           char *out, size_t out_sz) {
    static const struct {
        const char *sdl_name;
        int btn_idx;
    } fields[] = {
        {"a", GIZLET_BTN_A},
        {"b", GIZLET_BTN_B},
        {"x", GIZLET_BTN_X},
        {"y", GIZLET_BTN_Y},
        {"leftshoulder", GIZLET_BTN_L1},
        {"rightshoulder", GIZLET_BTN_R1},
        {"lefttrigger", GIZLET_BTN_L2},
        {"righttrigger", GIZLET_BTN_R2},
        {"back", GIZLET_BTN_SELECT},
        {"start", GIZLET_BTN_START},
        {"leftstick", GIZLET_BTN_L3},
        {"rightstick", GIZLET_BTN_R3},
        {"dpup", GIZLET_BTN_UP},
        {"dpdown", GIZLET_BTN_DOWN},
        {"dpleft", GIZLET_BTN_LEFT},
        {"dpright", GIZLET_BTN_RIGHT},
    };

    if (!cfg || !out || out_sz < 128) {
        return -1;
    }
    int n = snprintf(out, out_sz, "19000000010000008811000088010000,r36s_Gamepad,");
    if (n < 0 || (size_t)n >= out_sz) {
        return -1;
    }
    size_t pos = (size_t)n;
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        int code = first_code_from_csv(cfg->gamepad[fields[i].btn_idx]);
        if (code < 0) {
            continue;
        }
        int w = snprintf(out + pos, out_sz - pos, "%s:b%d,", fields[i].sdl_name, code);
        if (w < 0 || pos + (size_t)w >= out_sz) {
            return -1;
        }
        pos += (size_t)w;
    }
    int tail = snprintf(out + pos, out_sz - pos,
                        "guide:b10,leftx:a0,lefty:a1,rightx:a2,righty:a3,platform:Linux,");
    if (tail < 0 || pos + (size_t)tail >= out_sz) {
        return -1;
    }
    return 0;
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
