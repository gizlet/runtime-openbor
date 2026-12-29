#include "openbor_cfg.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void join_path(char *dst, size_t dst_sz, const char *base, const char *rel) {
    size_t blen = strlen(base);
    size_t rlen = strlen(rel);
    assert(blen + 1 + rlen + 1 <= dst_sz);
    memcpy(dst, base, blen);
    dst[blen] = '/';
    memcpy(dst + blen + 1, rel, rlen + 1);
}

static void create_empty_file(const char *path) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fclose(f);
}

static void assert_symlink_target(const char *path, const char *expected) {
    char buf[PATH_MAX];
    ssize_t n = readlink(path, buf, sizeof(buf) - 1);
    assert(n > 0);
    buf[n] = '\0';
    assert(strcmp(buf, expected) == 0);
}

static void test_valid_rel_entry(void) {
    assert(openbor_valid_rel_entry("game.pak") == 1);
    assert(openbor_valid_rel_entry("paks/streets_of_rage.PAK") == 1);
    assert(openbor_valid_rel_entry("dir/sub/mod") == 1);

    assert(openbor_valid_rel_entry(NULL) == 0);
    assert(openbor_valid_rel_entry("") == 0);
    assert(openbor_valid_rel_entry("/abs/game.pak") == 0);
    assert(openbor_valid_rel_entry("../escape.pak") == 0);
    assert(openbor_valid_rel_entry("paks/../escape.pak") == 0);
    assert(openbor_valid_rel_entry("paks/./game.pak") == 0);
    assert(openbor_valid_rel_entry("paks//game.pak") == 0);
    assert(openbor_valid_rel_entry("paks/") == 0);
    assert(openbor_valid_rel_entry("paks\\game.pak") == 0);
    assert(openbor_valid_rel_entry("paks/bad\nname.pak") == 0);
}

static void test_input_resolve_and_sdl_config(void) {
    struct openbor_input_cfg cfg;
    char sdl_cfg[1024];

    /* Token lookup matches real Linux xpad wire order and excludes Guide (Fn). */
    assert(strcmp(openbor_xbox360_sdl_token("south"), "b0") == 0);
    assert(strcmp(openbor_xbox360_sdl_token("east"), "b1") == 0);
    assert(strcmp(openbor_xbox360_sdl_token("west"), "b2") == 0);
    assert(strcmp(openbor_xbox360_sdl_token("north"), "b3") == 0);
    assert(strcmp(openbor_xbox360_sdl_token("left_trigger"), "a2") == 0);
    assert(strcmp(openbor_xbox360_sdl_token("right_trigger"), "a5") == 0);
    assert(openbor_xbox360_sdl_token("guide") == NULL);

    /* Default (and UI-only swap_ab without custom file) emits standard Xbox 360 layout. */
    openbor_parse_input_sh(NULL, &cfg);
    assert(openbor_build_sdl_gamecontrollerconfig(&cfg, sdl_cfg, sizeof(sdl_cfg)) == 0);
    assert(strstr(sdl_cfg, "030081b85e0400008e02000010010000,Microsoft X-Box 360 pad,a:b0,b:b1,x:b2,y:b3,") == sdl_cfg);
    assert(strstr(sdl_cfg, "\n030000005e0400008e02000010010000,Microsoft X-Box 360 pad,a:b0,b:b1,x:b2,y:b3,") != NULL);
    assert(strstr(sdl_cfg, "r36s_Gamepad") == NULL);
    assert(strstr(sdl_cfg, "guide:b8,leftx:a0,lefty:a1,rightx:a3,righty:a4,platform:Linux,") != NULL);

    /* Custom file remap preserves user bindings (including swapped shoulders & face buttons). */
    const char *sh_custom =
        "GIZLET_INPUT_VERSION=1\n"
        "GIZLET_INPUT_FROM_FILE=1\n"
        "GIZLET_SWAP_AB_RESOLVED=1\n"
        "GIZLET_GAMEPAD_A=south\n"
        "GIZLET_GAMEPAD_B=east\n"
        "GIZLET_GAMEPAD_X=north\n"
        "GIZLET_GAMEPAD_Y=west\n"
        "GIZLET_GAMEPAD_L1=right_shoulder\n"
        "GIZLET_GAMEPAD_R1=left_shoulder\n"
        "GIZLET_GAMEPAD_START='start'\n"
        "GIZLET_GAMEPAD_SELECT=\"back\"\n";
    openbor_parse_input_sh(sh_custom, &cfg);
    assert(cfg.from_file == 1);
    assert(cfg.swap_ab == 1);
    assert(openbor_build_sdl_gamecontrollerconfig(&cfg, sdl_cfg, sizeof(sdl_cfg)) == 0);
    assert(strstr(sdl_cfg, "030081b85e0400008e02000010010000,Microsoft X-Box 360 pad,a:b1,b:b0,x:b2,y:b3,leftshoulder:b5,rightshoulder:b4,") == sdl_cfg);
}

static void test_workspace_file_and_dir_and_symlink_defense(void) {
    char tmp_tmpl[] = "/tmp/openbor-cfg-test-XXXXXX";
    char *tmp = mkdtemp(tmp_tmpl);
    assert(tmp != NULL);

    char game_dir[PATH_MAX], save_dir[PATH_MAX], paks_sub[PATH_MAX];
    char pak1[PATH_MAX], pak2[PATH_MAX], raw_entry[PATH_MAX];
    join_path(game_dir, sizeof(game_dir), tmp, "game");
    join_path(save_dir, sizeof(save_dir), tmp, "save");
    join_path(paks_sub, sizeof(paks_sub), game_dir, "mods");
    assert(mkdir(game_dir, 0755) == 0);
    assert(mkdir(save_dir, 0755) == 0);
    assert(mkdir(paks_sub, 0755) == 0);

    join_path(pak1, sizeof(pak1), paks_sub, "alpha.pak");
    join_path(pak2, sizeof(pak2), paks_sub, "beta.PAK");
    join_path(raw_entry, sizeof(raw_entry), game_dir, "custommod");
    create_empty_file(pak1);
    create_empty_file(pak2);
    create_empty_file(raw_entry);

    /* Case 1: Single .pak file entry */
    char pak_arg[PATH_MAX];
    assert(openbor_prepare_workspace(save_dir, game_dir, "mods/alpha.pak", pak_arg, sizeof(pak_arg)) == 0);
    assert(strcmp(pak_arg, "Paks/alpha.pak") == 0);

    char link_path[PATH_MAX];
    join_path(link_path, sizeof(link_path), save_dir, "work/Saves");
    assert_symlink_target(link_path, "../Saves");
    join_path(link_path, sizeof(link_path), save_dir, "work/ScreenShots");
    assert_symlink_target(link_path, "../ScreenShots");
    join_path(link_path, sizeof(link_path), save_dir, "work/Logs");
    assert_symlink_target(link_path, "../Logs");
    join_path(link_path, sizeof(link_path), save_dir, "work/Paks/alpha.pak");
    assert_symlink_target(link_path, pak1);

    /* Case 2: Non-.pak file entry gets .pak suffix in Paks/ and stale symlink is cleared */
    assert(openbor_prepare_workspace(save_dir, game_dir, "custommod", pak_arg, sizeof(pak_arg)) == 0);
    assert(strcmp(pak_arg, "Paks/custommod.pak") == 0);
    join_path(link_path, sizeof(link_path), save_dir, "work/Paks/alpha.pak");
    assert(access(link_path, F_OK) != 0);
    join_path(link_path, sizeof(link_path), save_dir, "work/Paks/custommod.pak");
    assert_symlink_target(link_path, raw_entry);

    /* Case 3: Directory entry with multiple .pak files exposes all and clears pak_arg */
    assert(openbor_prepare_workspace(save_dir, game_dir, "mods", pak_arg, sizeof(pak_arg)) == 0);
    assert(pak_arg[0] == '\0');
    join_path(link_path, sizeof(link_path), save_dir, "work/Paks/alpha.pak");
    assert_symlink_target(link_path, pak1);
    join_path(link_path, sizeof(link_path), save_dir, "work/Paks/beta.PAK");
    assert_symlink_target(link_path, pak2);

    /* Case 4: Symlink escape defense on save_dir/Saves */
    char evil_save[PATH_MAX], victim_dir[PATH_MAX], evil_saves_link[PATH_MAX];
    join_path(evil_save, sizeof(evil_save), tmp, "evil-save");
    join_path(victim_dir, sizeof(victim_dir), tmp, "victim");
    join_path(evil_saves_link, sizeof(evil_saves_link), evil_save, "Saves");
    assert(mkdir(evil_save, 0755) == 0);
    assert(mkdir(victim_dir, 0755) == 0);
    assert(symlink(victim_dir, evil_saves_link) == 0);
    assert(openbor_prepare_workspace(evil_save, game_dir, "mods/alpha.pak", pak_arg, sizeof(pak_arg)) != 0);
    assert(errno == ELOOP || errno == ENOTDIR);
}

int main(void) {
    test_valid_rel_entry();
    test_input_resolve_and_sdl_config();
    test_workspace_file_and_dir_and_symlink_defense();
    printf("openbor_cfg_test: ALL PASSED\n");
    return 0;
}
