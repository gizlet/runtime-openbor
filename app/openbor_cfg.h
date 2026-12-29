#ifndef OPENBOR_CFG_H
#define OPENBOR_CFG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Validates a relative --entry path (no leading/trailing '/', no '..', no '.',
 * no backslashes, no control characters, no empty segments). */
int openbor_valid_rel_entry(const char *entry);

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
