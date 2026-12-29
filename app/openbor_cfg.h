#ifndef OPENBOR_CFG_H
#define OPENBOR_CFG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENBOR_CFG_MAX_STR 512

enum {
    GIZLET_BTN_UP = 0,
    GIZLET_BTN_DOWN,
    GIZLET_BTN_LEFT,
    GIZLET_BTN_RIGHT,
    GIZLET_BTN_A,
    GIZLET_BTN_B,
    GIZLET_BTN_X,
    GIZLET_BTN_Y,
    GIZLET_BTN_L1,
    GIZLET_BTN_R1,
    GIZLET_BTN_L2,
    GIZLET_BTN_R2,
    GIZLET_BTN_SELECT,
    GIZLET_BTN_START,
    GIZLET_BTN_L3,
    GIZLET_BTN_R3,
    GIZLET_BTN_COUNT
};

struct openbor_input_cfg {
    int from_file;
    int swap_ab;
    char gamepad[GIZLET_BTN_COUNT][OPENBOR_CFG_MAX_STR];
};

/* Validates a relative --entry path (no leading/trailing '/', no '..', no '.',
 * no backslashes, no control characters, no empty segments). */
int openbor_valid_rel_entry(const char *entry);

/* Parses `gizlet input resolve --sh` output into cfg with sensible defaults. */
void openbor_parse_input_sh(const char *sh_text, struct openbor_input_cfg *out);

/* Maps a Gizlet logical gamepad position (e.g. "east", "left_shoulder") to
 * the canonical Xbox 360 virtual gamepad SDL2 token (e.g. "b1", "a2", "h0.1"),
 * or NULL if unsupported/reserved ("guide" returns NULL because Gizlet OS owns Fn). */
const char *openbor_xbox360_sdl_token(const char *pos);

/* Builds newline-separated SDL2 SDL_GAMECONTROLLERCONFIG lines (CRC16 + zero-CRC)
 * for Gizlet OS's canonical Xbox 360 virtual gamepad (`Microsoft X-Box 360 pad`)
 * from cfg, preserving user remaps while defaulting to standard Xbox layout. */
int openbor_build_sdl_gamecontrollerconfig(const struct openbor_input_cfg *cfg,
                                           char *out, size_t out_sz);

/* Prepares an isolated writable OpenBOR workspace under save_dir:
 *   <save_dir>/Saves, <save_dir>/ScreenShots, <save_dir>/Logs
 *   <save_dir>/work/{Saves,ScreenShots,Logs} -> ../{Saves,ScreenShots,Logs}
 *   <save_dir>/work/Paks/<name>.pak -> <game_root>/<entry_rel> (or .pak files
 *   inside <game_root>/<entry_rel> when entry_rel is a directory).
 *
 * Writes the relative packfile argument (e.g. "Paks/game.pak") into
 * pak_arg_out when a single .pak should be launched directly, or sets
 * pak_arg_out to "" when multiple .pak files are exposed for OpenBOR's menu.
 * Returns 0 on success, -1 on error (with errno set). */
int openbor_prepare_workspace(const char *save_dir,
                              const char *game_root,
                              const char *entry_rel,
                              char *pak_arg_out,
                              size_t pak_arg_sz);

#ifdef __cplusplus
}
#endif

#endif
