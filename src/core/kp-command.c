/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kp-command.h"
#include <string.h>

struct _KpCommand {
  char   *name;
  KpRect  rect;
  guint32 *old_px;
  guint32 *new_px;
  KpImage *image;    /* whole-image commands: the off-screen generation */
  gsize   bytes;
};

KpCommand *
kp_command_region_new(const char *name, KpRect rect, const guint32 *old_px, const guint32 *new_px)
{
  gsize n = (gsize) rect.w * rect.h;

  KpCommand *cmd = g_new0(KpCommand, 1);
  cmd->name = g_strdup(name ? name : "edit");
  cmd->rect = rect;
  cmd->old_px = g_new(guint32, n);
  cmd->new_px = g_new(guint32, n);
  memcpy(cmd->old_px, old_px, n * sizeof(guint32));
  memcpy(cmd->new_px, new_px, n * sizeof(guint32));
  cmd->bytes = 2 * n * sizeof(guint32) + sizeof(KpCommand) + strlen(cmd->name) + 1;
  return cmd;
}

KpCommand *
kp_command_image_new(const char *name, KpImage *before)
{
  g_return_val_if_fail(before != NULL, NULL);

  KpCommand *cmd = g_new0(KpCommand, 1);
  cmd->name = g_strdup(name ? name : "edit");
  cmd->image = before;
  cmd->bytes = kp_image_size_in_bytes(before) + sizeof(KpCommand) + strlen(cmd->name) + 1;
  return cmd;
}

const char *
kp_command_name(const KpCommand *cmd)
{
  return cmd->name;
}

gsize
kp_command_size_in_bytes(const KpCommand *cmd)
{
  return cmd->bytes;
}

void
kp_command_undo(KpCommand *cmd, KpImage **img)
{
  if (cmd->image) {          /* swap the off-screen generation in */
    KpImage *cur = *img;
    *img = cmd->image;
    cmd->image = cur;
    return;
  }
  kp_image_region_put(*img, cmd->rect, cmd->old_px);
}

void
kp_command_redo(KpCommand *cmd, KpImage **img)
{
  if (cmd->image) {          /* the swap is its own inverse */
    KpImage *cur = *img;
    *img = cmd->image;
    cmd->image = cur;
    return;
  }
  kp_image_region_put(*img, cmd->rect, cmd->new_px);
}

void
kp_command_free(KpCommand *cmd)
{
  if (!cmd)
    return;
  g_free(cmd->name);
  g_free(cmd->old_px);
  g_free(cmd->new_px);
  kp_image_free(cmd->image);
  g_free(cmd);
}

/* --------------------------------------------------------------- history */

struct _KpHistory {
  GQueue undo_stack;   /* oldest at head, newest at tail */
  GQueue redo_stack;   /* newest at head */
  gsize  used;
  gsize  budget;
};

KpHistory *
kp_history_new(gsize memory_budget_bytes)
{
  KpHistory *h = g_new0(KpHistory, 1);
  g_queue_init(&h->undo_stack);
  g_queue_init(&h->redo_stack);
  h->budget = memory_budget_bytes > 0 ? memory_budget_bytes : KP_HISTORY_DEFAULT_BUDGET;
  return h;
}

void
kp_history_free(KpHistory *h)
{
  if (!h)
    return;
  kp_history_clear(h);
  g_free(h);
}

void
kp_history_clear(KpHistory *h)
{
  while (h->undo_stack.length)
    kp_command_free(g_queue_pop_tail(&h->undo_stack));
  while (h->redo_stack.length)
    kp_command_free(g_queue_pop_head(&h->redo_stack));
  h->used = 0;
}

void
kp_history_push(KpHistory *h, KpCommand *cmd)
{
  g_return_if_fail(cmd != NULL);

  /* A new edit invalidates the redo branch. */
  while (h->redo_stack.length)
    kp_command_free(g_queue_pop_head(&h->redo_stack));

  g_queue_push_tail(&h->undo_stack, cmd);
  h->used += kp_command_size_in_bytes(cmd);

  /* Trim the oldest edits, but never the one we just made. */
  while (h->used > h->budget && h->undo_stack.length > 1) {
    KpCommand *oldest = g_queue_pop_head(&h->undo_stack);
    h->used -= kp_command_size_in_bytes(oldest);
    kp_command_free(oldest);
  }
}

gboolean kp_history_can_undo(const KpHistory *h) { return h->undo_stack.length > 0; }
gboolean kp_history_can_redo(const KpHistory *h) { return h->redo_stack.length > 0; }

const char *
kp_history_undo_name(const KpHistory *h)
{
  return h->undo_stack.length
           ? kp_command_name(g_queue_peek_tail((GQueue *) &h->undo_stack)) : NULL;
}

const char *
kp_history_redo_name(const KpHistory *h)
{
  return h->redo_stack.length
           ? kp_command_name(g_queue_peek_head((GQueue *) &h->redo_stack)) : NULL;
}

gboolean
kp_history_undo(KpHistory *h, KpImage **img)
{
  if (!kp_history_can_undo(h))
    return FALSE;

  KpCommand *cmd = g_queue_pop_tail(&h->undo_stack);
  h->used -= kp_command_size_in_bytes(cmd);
  kp_command_undo(cmd, img);
  g_queue_push_head(&h->redo_stack, cmd);
  return TRUE;
}

gboolean
kp_history_redo(KpHistory *h, KpImage **img)
{
  if (!kp_history_can_redo(h))
    return FALSE;

  KpCommand *cmd = g_queue_pop_head(&h->redo_stack);
  kp_command_redo(cmd, img);
  g_queue_push_tail(&h->undo_stack, cmd);
  h->used += kp_command_size_in_bytes(cmd);
  return TRUE;
}

gsize kp_history_memory_used(const KpHistory *h) { return h->used; }
guint kp_history_undo_depth(const KpHistory *h)  { return h->undo_stack.length; }
gsize kp_history_budget(const KpHistory *h)      { return h->budget; }

void
kp_history_set_budget(KpHistory *h, gsize bytes)
{
  h->budget = bytes;
  while (h->used > h->budget && h->undo_stack.length > 1) {
    KpCommand *oldest = g_queue_pop_head(&h->undo_stack);
    h->used -= kp_command_size_in_bytes(oldest);
    kp_command_free(oldest);
  }
}
