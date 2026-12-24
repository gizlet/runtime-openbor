#include "openbor_cfg.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
    const char *sh =
        "GIZLET_INPUT_VERSION=1\n"
        "GIZLET_SWAP_AB_RESOLVED=1\n"
        "GIZLET_GAMEPAD_A=south\n"
        "GIZLET_GAMEPAD_B=east\n"
        "GIZLET_GAMEPAD_X=north\n"
        "GIZLET_GAMEPAD_Y=west\n"
        "GIZLET_GAMEPAD_START='start'\n"
        "GIZLET_GAMEPAD_SELECT=\"back\"\n";

    struct openbor_input_cfg cfg;
    openbor_parse_input_sh(sh, &cfg);
    assert(cfg.swap_ab == 1);
    assert(openbor_r36s_gamepad_btn("south") == 0);
    assert(openbor_r36s_gamepad_btn("east") == 1);
    assert(openbor_r36s_gamepad_btn("guide") == -1);

    char sdl_cfg[1024];
    assert(openbor_build_sdl_gamecontrollerconfig(&cfg, sdl_cfg, sizeof(sdl_cfg)) == 0);
    assert(strstr(sdl_cfg, "19000000010000008811000088010000,r36s_Gamepad,") == sdl_cfg);
    assert(strstr(sdl_cfg, "a:b0,") != NULL);
    assert(strstr(sdl_cfg, "b:b1,") != NULL);
    assert(strstr(sdl_cfg, "guide:b10,") != NULL);
    assert(strstr(sdl_cfg, "platform:Linux,") != NULL);
}

static void test_workspace_file_and_dir_and_symlink_defense(void) {
    char tmp_tmpl[] = "/tmp/openbor-cfg-test-XXXXXX";
    char *tmp = mkdtemp(tmp_tmpl);
    assert(tmp != NULL);

    char game_dir[PATH_MAX], save_dir[PATH_MAX], paks_sub[PATH_MAX];
    char pak1[PATH_MAX], pak2[PATH_MAX], raw_entry[PATH_MAX];
    snprintf(game_dir, sizeof(game_dir), "%s/game", tmp);
    snprintf(save_dir, sizeof(save_dir), "%s/save", tmp);
    snprintf(paks_sub, sizeof(paks_sub), "%s/mods", game_dir);
    assert(mkdir(game_dir, 0755) == 0);
    assert(mkdir(save_dir, 0755) == 0);
    assert(mkdir(paks_sub, 0755) == 0);

    snprintf(pak1, sizeof(pak1), "%s/alpha.pak", paks_sub);
    snprintf(pak2, sizeof(pak2), "%s/beta.PAK", paks_sub);
    snprintf(raw_entry, sizeof(raw_entry), "%s/custommod", game_dir);
    create_empty_file(pak1);
    create_empty_file(pak2);
    create_empty_file(raw_entry);

    /* Case 1: Single .pak file entry */
    char pak_arg[PATH_MAX];
    assert(openbor_prepare_workspace(save_dir, game_dir, "mods/alpha.pak", pak_arg, sizeof(pak_arg)) == 0);
    assert(strcmp(pak_arg, "Paks/alpha.pak") == 0);

    char link_path[PATH_MAX];
    snprintf(link_path, sizeof(link_path), "%s/work/Saves", save_dir);
    assert_symlink_target(link_path, "../Saves");
    snprintf(link_path, sizeof(link_path), "%s/work/ScreenShots", save_dir);
    assert_symlink_target(link_path, "../ScreenShots");
    snprintf(link_path, sizeof(link_path), "%s/work/Logs", save_dir);
    assert_symlink_target(link_path, "../Logs");
    snprintf(link_path, sizeof(link_path), "%s/work/Paks/alpha.pak", save_dir);
    assert_symlink_target(link_path, pak1);

    /* Case 2: Non-.pak file entry gets .pak suffix in Paks/ and stale symlink is cleared */
    assert(openbor_prepare_workspace(save_dir, game_dir, "custommod", pak_arg, sizeof(pak_arg)) == 0);
    assert(strcmp(pak_arg, "Paks/custommod.pak") == 0);
    snprintf(link_path, sizeof(link_path), "%s/work/Paks/alpha.pak", save_dir);
    assert(access(link_path, F_OK) != 0);
    snprintf(link_path, sizeof(link_path), "%s/work/Paks/custommod.pak", save_dir);
    assert_symlink_target(link_path, raw_entry);

    /* Case 3: Directory entry with multiple .pak files exposes all and clears pak_arg */
    assert(openbor_prepare_workspace(save_dir, game_dir, "mods", pak_arg, sizeof(pak_arg)) == 0);
    assert(pak_arg[0] == '\0');
    snprintf(link_path, sizeof(link_path), "%s/work/Paks/alpha.pak", save_dir);
    assert_symlink_target(link_path, pak1);
    snprintf(link_path, sizeof(link_path), "%s/work/Paks/beta.PAK", save_dir);
    assert_symlink_target(link_path, pak2);

    /* Case 4: Symlink escape defense on save_dir/Saves */
    char evil_save[PATH_MAX], victim_dir[PATH_MAX], evil_saves_link[PATH_MAX];
    snprintf(evil_save, sizeof(evil_save), "%s/evil-save", tmp);
    snprintf(victim_dir, sizeof(victim_dir), "%s/victim", tmp);
    snprintf(evil_saves_link, sizeof(evil_saves_link), "%s/Saves", evil_save);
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
