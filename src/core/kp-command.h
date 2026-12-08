/* kp-command.h - undo/redo with a memory budget.
 *
 * KolourPaint's design (commands/kpCommand.h, kpCommandSize, kpCommandHistory):
 * every mutation is an object that knows how to undo and redo itself, *and* how
 * much memory it costs. The history trims its oldest entries to stay under a
 * budget, which is what makes undo feel unlimited on a big canvas without
 * eating all the RAM. We keep that, and use KolourPaint's simplest and most
 * general command shape: a rectangle plus before/after pixel buffers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef KP_COMMAND_H
#define KP_COMMAND_H

#include <glib.h>
#include "kp-image.h"

#define KP_HISTORY_DEFAULT_BUDGET (64u * 1024u * 1024u)

typedef struct _KpCommand KpCommand;

/* A region command: restore old_px on undo, new_px on redo. */
KpCommand  *kp_command_region_new(const char *name, KpRect rect,
                                  const guint32 *old_px, const guint32 *new_px);

/* A whole-image command - crop, resize, rotate change the canvas size, so a
 * rectangle is not enough. The command owns the image generation that is *not*
 * on screen, and undo/redo swap it with the caller's slot: no pixel copies,
 * and nothing is ever owned twice (KolourPaint's kpCommandImageResize does the
 * same with its two kpImage pointers). The caller must keep its KpImage*
 * pointing at whatever the swap leaves there. */
KpCommand  *kp_command_image_new(const char *name, KpImage *before); /* takes ownership */

const char *kp_command_name(const KpCommand *cmd);
gsize       kp_command_size_in_bytes(const KpCommand *cmd);
void        kp_command_undo(KpCommand *cmd, KpImage **img);
void        kp_command_redo(KpCommand *cmd, KpImage **img);
void        kp_command_free(KpCommand *cmd);

typedef struct _KpHistory KpHistory;

KpHistory *kp_history_new(gsize memory_budget_bytes);
void       kp_history_free(KpHistory *h);

/* The command has already been applied to the image when it is pushed. */
void       kp_history_push(KpHistory *h, KpCommand *cmd);

gboolean   kp_history_can_undo(const KpHistory *h);
gboolean   kp_history_can_redo(const KpHistory *h);
const char *kp_history_undo_name(const KpHistory *h);
const char *kp_history_redo_name(const KpHistory *h);
gboolean   kp_history_undo(KpHistory *h, KpImage **img);
gboolean   kp_history_redo(KpHistory *h, KpImage **img);
void       kp_history_clear(KpHistory *h);

gsize      kp_history_memory_used(const KpHistory *h);
guint      kp_history_undo_depth(const KpHistory *h);
void       kp_history_set_budget(KpHistory *h, gsize bytes);
gsize      kp_history_budget(const KpHistory *h);

#endif /* KP_COMMAND_H */
