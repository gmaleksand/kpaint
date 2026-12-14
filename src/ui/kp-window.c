/* kp-window.c - main window: header bar, tool/options bars, canvas, status bar.
 *
 * KolourPaint builds this in kpMainWindow with KActionCollection + XMLGUI; the
 * GTK4 equivalent is GAction + widgets built here. UI is constructed in code
 * for now; moving it to a .ui file is a mechanical M1 step.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "kp-window.h"
#include "kp-canvas.h"
#include "kp-document.h"
#include "kp-tool.h"
#include "kp-command.h"
#include "kp-effects.h"
#include "kp-export.h"
#include <math.h>
#include <pango/pangocairo.h>

#ifndef _
#define _(s) (s)
#endif
#ifndef N_
#define N_(s) (s)          /* mark for translation, translate at use */
#endif

/* New / Open / Close all stop at the unsaved-changes prompt; the operation
 * that got stopped is remembered so choosing Save can resume it once the
 * (asynchronous) save actually lands. */
enum { PENDING_NONE, PENDING_NEW, PENDING_OPEN, PENDING_CLOSE };

static void action_open(GSimpleAction *action, GVariant *param, gpointer user_data);
static void apply_image_command(KpWindow *self, KpImage *next, const char *name);

struct _KpWindow {
  AdwApplicationWindow parent_instance;

  KpDocument     *doc;
  KpHistory      *history;
  KpCanvas       *canvas;
  GtkWidget      *scrolled;
  AdwToastOverlay *toasts;

  AdwWindowTitle *title;
  GtkWidget      *undo_button;
  GtkWidget      *redo_button;
  GtkWidget      *zoom_label;
  GtkWidget      *zoom_menu;
  GtkWidget      *size_label;
  GtkWidget      *cursor_label;
  GtkWidget      *history_label;
  GtkWidget      *primary_button;
  GtkWidget      *secondary_button;
  GtkColorDialog *color_dialog;   /* shared by both color buttons */
  GHashTable     *tool_buttons;   /* id -> GtkToggleButton */
  KpTool         *tool;
  GCancellable   *cancellable;    /* cancels a clipboard read on teardown */
  AdwDialog      *effects_dialog; /* the More Effects dialog, while it is open */
  /* remembered export qualities, 0..100 (defaults set in init);
   * Ctrl+S saves at these, the Save As dialog edits them */
  int             jpeg_quality;
  int             webp_quality;
  int             pngquant_quality;
  int             pending;        /* operation waiting on the unsaved-changes prompt */
  KpRect          paste_rect;     /* the selection a paste created, if any */
  gboolean        has_paste_rect;
  AdwDialog      *confirm_dialog; /* the prompt, while it is up */
  int             last_effect;    /* remembered choice, like kpSettings does */
  GInputStream   *paste_stream;   /* the clipboard bytes, while they are decoded */

  /* What this window last put on the clipboard. The X selection can be taken
   * over by a clipboard manager the moment we copy, and GDK then drops our
   * local content - a Ctrl+V straight after a Ctrl+C would find nothing. Keep
   * our own copy so the paste still works. */
  KpImage        *last_copy;

  /* Text tool options (KolourPaint's text toolbar): only shown while the text
   * tool is the active one. */
  GtkWidget      *text_options;
  GtkWidget      *font_family;
  GtkWidget      *font_size;

};

struct _KpWindowClass {
  AdwApplicationWindowClass parent_class;
};

static void kp_window_finalize(GObject *obj);

G_DEFINE_TYPE(KpWindow, kp_window, ADW_TYPE_APPLICATION_WINDOW)

static void
kp_window_class_init(KpWindowClass *klass)
{
  GObjectClass *oc = G_OBJECT_CLASS(klass);
  oc->finalize = kp_window_finalize;
}

static void
kp_window_finalize(GObject *obj)
{
  KpWindow *self = KP_WINDOW(obj);

  /* The canvas dies with the window, so by here nothing still points at the
   * image or the history. Without this the undo snapshots - a full image copy
   * per command - outlive the window: LeakSanitizer measured 9.6 MB of them in
   * the test suite. */
  g_clear_object(&self->cancellable);
  g_clear_object(&self->paste_stream);
  g_clear_object(&self->color_dialog);
  if (self->last_copy)
    kp_image_free(self->last_copy);

  kp_document_free(self->doc);
  self->doc = NULL;
  kp_history_free(self->history);
  self->history = NULL;
  g_clear_pointer(&self->tool_buttons, g_hash_table_destroy);

  G_OBJECT_CLASS(kp_window_parent_class)->finalize(obj);
}

/* ------------------------------------------------------------- helpers */

static KpColor
rgba_to_color(const GdkRGBA *rgba)
{
  return kp_color_new((guint8) (rgba->red * 255.0 + 0.5),
                      (guint8) (rgba->green * 255.0 + 0.5),
                      (guint8) (rgba->blue * 255.0 + 0.5),
                      (guint8) (rgba->alpha * 255.0 + 0.5));
}

static GdkRGBA
color_to_rgba(KpColor c)
{
  GdkRGBA rgba = { c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a / 255.0 };
  return rgba;
}

static void
update_title(KpWindow *self)
{
  const char *name = kp_document_display_name(self->doc);
  char *title = g_strdup_printf("%s%s", kp_document_is_modified(self->doc) ? "* " : "", name);

  adw_window_title_set_title(self->title, title);
  adw_window_title_set_subtitle(self->title, kp_document_path(self->doc) ? "" : _("Unsaved"));
  gtk_window_set_title(GTK_WINDOW(self), title);
  g_free(title);
}

/* KolourPaint's addNeedingContentCommand(): a floating selection is pixels
 * held above the canvas and a text box is characters held above it, so anything
 * that reads the image wholesale - undo, a crop, an effect, a save - has to put
 * both back first. Text goes first: it is the topmost thing on the canvas. */
static void
settle(KpWindow *self, const char *name)
{
  kp_canvas_commit_text(self->canvas);
  kp_canvas_merge_floating(self->canvas, name);
}

static void
update_status(KpWindow *self)
{
  KpImage *img = kp_document_image(self->doc);

  /* KolourPaint's status bar has a slot for the shape being dragged out
   * (kpMainWindow::setStatusBarShapeSize). A rubber band is not a selection
   * yet, but it is the selection the mouse-up makes, so its size belongs in the
   * same place the selection's does - that is the number you want while the
   * band is still moving, not after it landed. */
  KpPreviewKind kind;
  KpRect band;
  kp_canvas_get_preview(self->canvas, &kind, &band);
  gboolean dragging = kind == KP_PREVIEW_SELECTION && kp_rect_valid(band);

  KpRect sel = kp_canvas_get_selection(self->canvas);

  if (dragging || kp_canvas_has_selection(self->canvas)) {
    KpRect r = dragging ? band : sel;
    char *size = g_strdup_printf("%d × %d, selection %d × %d",
                                 kp_image_width(img), kp_image_height(img), r.w, r.h);
    gtk_label_set_text(GTK_LABEL(self->size_label), size);
    g_free(size);
  } else {
    char *size = g_strdup_printf("%d × %d", kp_image_width(img), kp_image_height(img));
    gtk_label_set_text(GTK_LABEL(self->size_label), size);
    g_free(size);
  }

  char *zoom = g_strdup_printf("%d%%", (int) lround(kp_canvas_get_zoom(self->canvas) * 100.0));
  gtk_label_set_text(GTK_LABEL(self->zoom_label), zoom);
  g_free(zoom);

  /* KolourPaint's undo/redo buttons say what they will undo; a bare count is
   * no use when the thing you want to undo is three steps back. */
  const char *undo_name = kp_history_undo_name(self->history);
  const char *redo_name = kp_history_redo_name(self->history);

  char *hist = undo_name ? g_strdup_printf(_("Undo %s"), undo_name)
                         : g_strdup(_("Nothing to undo"));
  gtk_label_set_text(GTK_LABEL(self->history_label), hist);
  g_free(hist);

  char *tip = undo_name ? g_strdup_printf(_("Undo %s"), undo_name) : g_strdup(_("Undo"));
  gtk_widget_set_tooltip_text(self->undo_button, tip);
  g_free(tip);

  tip = redo_name ? g_strdup_printf(_("Redo %s"), redo_name) : g_strdup(_("Redo"));
  gtk_widget_set_tooltip_text(self->redo_button, tip);
  g_free(tip);

  gtk_widget_set_sensitive(self->undo_button, kp_history_can_undo(self->history));
  gtk_widget_set_sensitive(self->redo_button, kp_history_can_redo(self->history));
}

/* The rubber band follows the pointer, and so does the size beside it. The
 * shape tools' previews fire the same signal and change nothing here, but the
 * pass is a handful of label writes next to the repaint it accompanies. */
static void
on_preview_changed(KpCanvas *canvas, gpointer user_data)
{
  (void) canvas;
  update_status(KP_WINDOW(user_data));
}

static gboolean
on_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode,
               GdkModifierType state, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) controller; (void) keycode; (void) state;

  /* The text tool needs the characters, not just the keycode: gdk_keyval_to_
   * unicode() gives them for anything printable (layout and shift applied).
   * A real IM context would be needed for input methods - see
   * kpToolText_InputMethodEvents.cpp - and that is the next step. */
  char utf8[8] = { 0 };
  guint ch = gdk_keyval_to_unicode(keyval);
  if (ch)
    g_unichar_to_utf8(ch, utf8);

  if (kp_canvas_key(self->canvas, keyval, utf8[0] ? utf8 : NULL))
    return TRUE;

  /* Escape with a selection up and nothing in progress to cancel: throw the
   * selection away. The selection tool answers Escape itself (select_key in
   * kp-tools.c); this is the same answer for every other tool, where there is
   * no tool to ask. */
  if (keyval == GDK_KEY_Escape && kp_canvas_has_selection(self->canvas)) {
    g_action_group_activate_action(G_ACTION_GROUP(self), "deselect", NULL);
    return TRUE;
  }

  return FALSE;
}

/* Every push is an edit, and the title, the discard prompt and the save
 * action all depend on the document knowing that it is dirty. */
static void
push_history(KpWindow *self, KpCommand *cmd)
{
  kp_history_push(self->history, cmd);
  kp_document_set_modified(self->doc, TRUE);
}

static void
on_canvas_modified(GtkWidget *widget, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) widget;
  kp_document_set_modified(self->doc, TRUE);
  update_title(self);
  update_status(self);
}

static void
on_cursor_moved(GtkWidget *widget, gint x, gint y, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) widget;
  char *text = g_strdup_printf("%d, %d", x, y);
  gtk_label_set_text(GTK_LABEL(self->cursor_label), text);
  g_free(text);
}

static void
set_document(KpWindow *self, KpDocument *doc)
{
  /* Only the in-flight clipboard stream belongs to the old document; the
   * cancellable is per-window (New / Open used to destroy it, which left a
   * later paste with no way to be cancelled when the window closed). */
  g_clear_object(&self->paste_stream);

  kp_document_free(self->doc);
  self->doc = doc;
  kp_history_clear(self->history);
  kp_canvas_set_image(self->canvas, kp_document_image(doc));
  update_title(self);
  update_status(self);
}

/* ------------------------------------------------------------- actions */

static void
do_new(KpWindow *self)
{
  set_document(self, kp_document_new(800, 600));
  kp_canvas_fit(self->canvas, gtk_widget_get_width(self->scrolled),
                gtk_widget_get_height(self->scrolled));
}

static void
continue_pending(KpWindow *self)
{
  int what = self->pending;
  self->pending = PENDING_NONE;

  switch (what) {
    case PENDING_NEW:   do_new(self); break;
    case PENDING_OPEN:  action_open(NULL, NULL, self); break;   /* forward declared */
    case PENDING_CLOSE: gtk_window_destroy(GTK_WINDOW(self)); break;
    default: break;
  }
}

static void
on_confirm_response(AdwAlertDialog *dialog, const char *response, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) dialog;

  if (!g_strcmp0(response, "discard")) {
    continue_pending(self);
    return;
  }

  if (!g_strcmp0(response, "save")) {
    GAction *save = g_action_map_lookup_action(G_ACTION_MAP(self), "save");
    if (save)
      g_action_activate(save, NULL);   /* the save path picks up self->pending */
    else
      self->pending = PENDING_NONE;
    return;
  }

  self->pending = PENDING_NONE;        /* Cancel, Escape, or the prompt dismissed */
}

static void
confirm_closed(AdwDialog *dialog, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  if (self->confirm_dialog == dialog)
    self->confirm_dialog = NULL;
}

/* KolourPaint never loses work silently; neither do we. */
static void
confirm_discard(KpWindow *self)
{
  AdwAlertDialog *dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(
      NULL, _("Discard your changes?")));
  adw_alert_dialog_set_body(dialog, _("Your work will be lost unless you save it."));

  adw_alert_dialog_add_responses(dialog,
                                 "cancel", _("Cancel"),
                                 "discard", _("Discard"),
                                 "save", _("Save…"), NULL);
  adw_alert_dialog_set_default_response(dialog, "save");
  adw_alert_dialog_set_close_response(dialog, "cancel");
  adw_alert_dialog_set_response_appearance(dialog, "discard", ADW_RESPONSE_DESTRUCTIVE);

  g_signal_connect(dialog, "response", G_CALLBACK(on_confirm_response), self);
  g_signal_connect(dialog, "closed", G_CALLBACK(confirm_closed), self);

  self->confirm_dialog = ADW_DIALOG(dialog);
  adw_dialog_present(ADW_DIALOG(dialog), GTK_WIDGET(self));
}

static gboolean
on_close_request(GtkWindow *window, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) window;

  if (!kp_document_is_modified(self->doc))
    return FALSE;                      /* nothing at stake, let it close */

  self->pending = PENDING_CLOSE;
  confirm_discard(self);
  return TRUE;                         /* stopped; the prompt decides */
}

void
kp_window_set_accels(GtkApplication *app)
{
  static const struct { const char *action; const char *accels[3]; } map[] = {
    { "win.new",      { "<primary>n", NULL, NULL } },
    { "win.open",     { "<primary>o", NULL, NULL } },
    { "win.save",     { "<primary>s", NULL, NULL } },
    { "win.save-as",  { "<primary><shift>s", NULL, NULL } },
    { "win.undo",     { "<primary>z", NULL, NULL } },
    { "win.redo",     { "<primary><shift>z", NULL, NULL } },
    /* "Ctrl++" is Ctrl+= on the layouts that need no Shift for +, and the
     * keyval is then "equal", not "plus": bind both or the shortcut is dead. */
    { "win.zoom-in",    { "<primary>plus", "<primary>equal", NULL } },
    { "win.zoom-out",   { "<primary>minus", "<primary>underscore", NULL } },
    { "win.zoom-actual",{ "<primary>0", NULL, NULL } },
    { "win.zoom-fit",   { "<primary><shift>f", NULL, NULL } },
    { "win.select-all",       { "<primary>a", NULL, NULL } },
    { "win.deselect",         { "<primary><shift>a", NULL, NULL } },
    { "win.cut",              { "<primary>x", NULL, NULL } },
    { "win.copy",             { "<primary>c", NULL, NULL } },
    { "win.paste",            { "<primary>v", NULL, NULL } },
    { "win.delete-selection", { "Delete", NULL, NULL } },
    /* KolourPaint's bindings, kept where they do not collide with GTK's */
    { "win.crop",             { "<primary>t", NULL, NULL } },
    { "win.auto-crop",        { "<primary>u", NULL, NULL } },
    { "win.resize",           { "<primary>e", NULL, NULL } },
    { "win.flip::v",          { "<primary>f", NULL, NULL } },
    { "win.rotate-90",        { "<primary><shift>Right", NULL, NULL } },
    { "win.rotate-270",       { "<primary><shift>Left", NULL, NULL } },
    { "win.rotate-dialog",    { "<primary>r", NULL, NULL } },
    { "win.skew",             { "<primary>k", NULL, NULL } },
    { "win.invert",           { "<primary>i", NULL, NULL } },
    { "win.clear",            { "<primary><shift>n", NULL, NULL } },
    { "win.more-effects",     { "<primary>m", NULL, NULL } },
    { NULL, { NULL, NULL, NULL } },
  };

  for (int i = 0; map[i].action; i++)
    gtk_application_set_accels_for_action(app, map[i].action, map[i].accels);

  /* Alt+letter tool selection, the equivalent of KolourPaint's palette keys */
  for (const GList *l = kp_tools(); l; l = l->next) {
    KpTool *t = l->data;
    if (!t->shortcut)
      continue;
    char *action = g_strdup_printf("win.tool::%s", t->id);
    char *accel = g_strdup_printf("<alt>%s", t->shortcut);
    const char *accels[] = { accel, NULL };
    gtk_application_set_accels_for_action(app, action, accels);
    g_free(action);
    g_free(accel);
  }
}

static void
action_new(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  if (kp_document_is_modified(self->doc)) {
    self->pending = PENDING_NEW;
    confirm_discard(self);
    return;
  }

  do_new(self);
}

/* gdk-pixbuf decides what can be read and written, so the chooser offers one
 * filter built from the installed pixbuf loaders plus the handful of formats
 * people actually type, plus a way out. */
static GListModel *
make_file_filters(void)
{
  static const struct { const char *name; const char *suffixes[4]; } formats[] = {
    { "PNG",           { "png", NULL, NULL } },
    { "JPEG",          { "jpg", "jpeg", NULL } },
    { "BMP",           { "bmp", NULL, NULL } },
    { "TIFF",          { "tif", "tiff", NULL } },
    { "Windows Icon",  { "ico", NULL, NULL } },
  };

  GListStore *store = g_list_store_new(GTK_TYPE_FILE_FILTER);

  GtkFileFilter *images = gtk_file_filter_new();
  gtk_file_filter_set_name(images, _("All Images"));
  gtk_file_filter_add_pixbuf_formats(images);
  g_list_store_append(store, images);
  g_object_unref(images);

  for (guint i = 0; i < G_N_ELEMENTS(formats); i++) {
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, _(formats[i].name));
    for (int k = 0; formats[i].suffixes[k]; k++)
      gtk_file_filter_add_suffix(f, formats[i].suffixes[k]);
    g_list_store_append(store, f);
    g_object_unref(f);
  }

  GtkFileFilter *all = gtk_file_filter_new();
  gtk_file_filter_set_name(all, _("All Files"));
  gtk_file_filter_add_pattern(all, "*");
  g_list_store_append(store, all);
  g_object_unref(all);

  return G_LIST_MODEL(store);
}

static void
open_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  GtkFileDialog *dialog = GTK_FILE_DIALOG(source);

  GError *error = NULL;
  GFile *file = gtk_file_dialog_open_finish(dialog, result, &error);
  if (!file) {
    if (!g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
      char *toast = g_strdup_printf(_("Open failed: %s"), error->message);
      adw_toast_overlay_add_toast(self->toasts, adw_toast_new(toast));
    }
    g_clear_error(&error);
    return;
  }

  char *path = g_file_get_path(file);
  g_object_unref(file);

  GError *load_error = NULL;
  KpDocument *doc = kp_document_load(path, &load_error);
  if (!doc) {
    char *toast = g_strdup_printf(_("Could not open %s: %s"), path,
                                  load_error ? load_error->message : "");
    adw_toast_overlay_add_toast(self->toasts, adw_toast_new(toast));
    g_clear_error(&load_error);
  } else {
    set_document(self, doc);
    kp_canvas_fit(self->canvas, gtk_widget_get_width(self->scrolled),
                  gtk_widget_get_height(self->scrolled));
  }
  g_free(path);
}

static void
action_open(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  if (kp_document_is_modified(self->doc) && self->pending != PENDING_OPEN) {
    self->pending = PENDING_OPEN;
    confirm_discard(self);
    return;
  }
  self->pending = PENDING_NONE;

  GtkFileDialog *dialog = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dialog, _("Open Image"));
  gtk_file_dialog_set_modal(dialog, TRUE);
  gtk_file_dialog_set_initial_folder(dialog, g_file_new_for_path(g_get_home_dir()));

  GListModel *filters = make_file_filters();
  gtk_file_dialog_set_filters(dialog, filters);
  GtkFileFilter *first = GTK_FILE_FILTER(g_list_model_get_item(filters, 0));
  gtk_file_dialog_set_default_filter(dialog, first);
  g_object_unref(first);
  g_object_unref(filters);

  gtk_file_dialog_open(dialog, GTK_WINDOW(self), NULL, open_finished, self);
  g_object_unref(dialog);
}

/* ------------------------------------------------------------- export
 *
 * Save As is an export dialog, not a plain file chooser: format (PNG
 * lossless, JPEG/WebP at a quality, or pngquant-compressed PNG), a
 * live preview of the exact encoded bytes with their file size, and -
 * for pngquant - the encoded palette, editable on top of the result.
 * Palette edits patch the PLTE bytes of the pngquant output (see
 * kp-export), so they change colours at the same file size.
 *
 * Ctrl+S keeps the quick path: it saves to the document's own path at
 * the remembered quality for that path's format. */
typedef struct {
  KpWindow   *self;
  GtkWidget  *dialog;
  GtkWidget  *filename;
  GtkWidget  *format_dropdown;
  GtkWidget  *quality_row;
  GtkWidget  *quality_scale;
  GtkWidget  *quality_value;
  GtkWidget  *preview;
  GtkWidget  *size_label;
  GtkWidget  *folder_label;
  GtkWidget  *save_button;
  GtkWidget  *palette_section;
  GtkWidget  *palette_flow;
  char       *folder;
  KpExportFormat formats[4];
  guint       n_formats;
  GBytes     *bytes;       /* what Save would write (palette-patched) */
  GBytes     *raw_bytes;   /* pngquant output before palette edits */
  GArray     *palette;     /* KpColor overrides, index order */
  guint       debounce_id;
  gboolean    saved;       /* set by the save handler before closing */
} KpExportState;

static int
export_quality_for(KpWindow *self, KpExportFormat format)
{
  switch (format) {
    case KP_EXPORT_JPEG:     return self->jpeg_quality;
    case KP_EXPORT_WEBP:     return self->webp_quality;
    case KP_EXPORT_PNGQUANT: return self->pngquant_quality;
    default:                 return 100;
  }
}

static void
export_set_quality(KpWindow *self, KpExportFormat format, int quality)
{
  quality = CLAMP(quality, 0, 100);
  switch (format) {
    case KP_EXPORT_JPEG:     self->jpeg_quality = quality; break;
    case KP_EXPORT_WEBP:     self->webp_quality = quality; break;
    case KP_EXPORT_PNGQUANT: self->pngquant_quality = quality; break;
    default: break;
  }
}

static KpExportFormat
export_current_format(KpExportState *state)
{
  guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(state->format_dropdown));
  return state->formats[MIN(selected, state->n_formats - 1)];
}

static void
export_state_free(gpointer data)
{
  KpExportState *state = (KpExportState *) data;
  if (state->debounce_id)
    g_source_remove(state->debounce_id);
  g_clear_pointer(&state->bytes, g_bytes_unref);
  g_clear_pointer(&state->raw_bytes, g_bytes_unref);
  g_clear_pointer(&state->palette, g_array_unref);
  g_free(state->folder);
  g_free(state);
}

static void
export_update_preview(KpExportState *state)
{
  if (!state->bytes) {
    gtk_picture_set_paintable(GTK_PICTURE(state->preview), NULL);
    return;
  }

  GInputStream *stream = g_memory_input_stream_new_from_bytes(state->bytes);
  GdkPixbuf *pb = gdk_pixbuf_new_from_stream(stream, NULL, NULL);
  g_object_unref(stream);
  if (pb) {
    GdkTexture *texture = gdk_texture_new_for_pixbuf(pb);
    gtk_picture_set_paintable(GTK_PICTURE(state->preview), GDK_PAINTABLE(texture));
    g_object_unref(texture);
    g_object_unref(pb);
  } else {
    gtk_picture_set_paintable(GTK_PICTURE(state->preview), NULL);
  }
}

static void
export_update_size_label(KpExportState *state)
{
  if (!state->bytes) {
    gtk_label_set_text(GTK_LABEL(state->size_label), _("Preview unavailable"));
    return;
  }

  KpImage *img = kp_document_image(state->self->doc);
  char *size = g_format_size(g_bytes_get_size(state->bytes));
  char *text = g_strdup_printf(_("%d × %d · %s"),
                               kp_image_width(img), kp_image_height(img), size);
  gtk_label_set_text(GTK_LABEL(state->size_label), text);
  g_free(size);
  g_free(text);
}

static void
export_palette_changed(GtkColorDialogButton *button, GParamSpec *pspec, gpointer user_data)
{
  (void) pspec;
  KpExportState *state = (KpExportState *) user_data;

  guint index = (guint) GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "kp-palette-index"));
  if (!state->palette || index >= state->palette->len || !state->raw_bytes)
    return;

  const GdkRGBA *rgba = gtk_color_dialog_button_get_rgba(button);
  if (!rgba)
    return;
  g_array_index(state->palette, KpColor, index) = rgba_to_color(rgba);

  GBytes *patched = NULL;
  if (kp_export_palette_patch(state->raw_bytes, state->palette, &patched)) {
    g_clear_pointer(&state->bytes, g_bytes_unref);
    state->bytes = patched;
    export_update_preview(state);
    export_update_size_label(state);   /* same size, by construction */
  }
}

static void
export_rebuild_palette(KpExportState *state)
{
  GtkFlowBox *flow = GTK_FLOW_BOX(state->palette_flow);

  GtkWidget *child;
  while ((child = gtk_widget_get_first_child(state->palette_flow)) != NULL)
    gtk_flow_box_remove(flow, child);

  if (!state->palette)
    return;

  for (guint i = 0; i < state->palette->len; i++) {
    /* palette alphas matter, so these get their own alpha-capable
     * dialog each (the button steals the reference, as in init) */
    GtkColorDialog *dialog = gtk_color_dialog_new();
    gtk_color_dialog_set_with_alpha(dialog, TRUE);
    GtkWidget *button = gtk_color_dialog_button_new(dialog);
    gtk_widget_set_name(button, "kp-palette-swatch");
    GdkRGBA rgba = color_to_rgba(g_array_index(state->palette, KpColor, i));
    gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(button), &rgba);
    gtk_widget_set_size_request(button, 30, 30);
    g_object_set_data(G_OBJECT(button), "kp-palette-index", GSIZE_TO_POINTER(i));
    g_signal_connect(button, "notify::rgba", G_CALLBACK(export_palette_changed), state);
    gtk_flow_box_append(flow, button);
  }
}

/* Encode the current choice and show exactly what Save would write.
 * Settling first makes the bytes the on-screen pixels, floating
 * selection included. pngquant runs synchronously; the debounce in
 * export_schedule keeps slider drags from queueing encodes. */
static void
export_refresh(KpExportState *state)
{
  KpWindow *self = state->self;
  KpExportFormat format = export_current_format(state);

  settle(self, NULL);

  GBytes *bytes = NULL;
  GError *error = NULL;
  if (!kp_export_encode(kp_document_image(self->doc), format,
                        export_quality_for(self, format), &bytes, &error)) {
    g_clear_pointer(&state->bytes, g_bytes_unref);
    g_clear_pointer(&state->raw_bytes, g_bytes_unref);
    g_clear_pointer(&state->palette, g_array_unref);
    export_rebuild_palette(state);
    export_update_preview(state);
    char *text = g_strdup_printf(_("Preview unavailable: %s"),
                                 error ? error->message : "");
    gtk_label_set_text(GTK_LABEL(state->size_label), text);
    g_free(text);
    gtk_widget_set_sensitive(state->save_button, FALSE);
    g_clear_error(&error);
    return;
  }

  g_clear_pointer(&state->bytes, g_bytes_unref);
  state->bytes = bytes;
  gtk_widget_set_sensitive(state->save_button, TRUE);

  g_clear_pointer(&state->raw_bytes, g_bytes_unref);
  g_clear_pointer(&state->palette, g_array_unref);
  if (format == KP_EXPORT_PNGQUANT) {
    state->raw_bytes = g_bytes_ref(bytes);
    kp_export_palette_extract(bytes, &state->palette);   /* may stay NULL */
  }
  export_rebuild_palette(state);
  export_update_preview(state);
  export_update_size_label(state);
}

static gboolean
export_regen_idle(gpointer user_data)
{
  KpExportState *state = (KpExportState *) user_data;
  state->debounce_id = 0;
  export_refresh(state);
  return G_SOURCE_REMOVE;
}

static void
export_schedule_refresh(KpExportState *state)
{
  if (state->debounce_id)
    g_source_remove(state->debounce_id);
  state->debounce_id = g_timeout_add(350, export_regen_idle, state);
}

/* "photo.png" with JPEG chosen becomes "photo.jpg": strip a known image
 * extension, then append the chosen format's. */
static char *
export_filename_for(const char *name, KpExportFormat format)
{
  const char *dot = strrchr(name, '.');
  const char *slash = strrchr(name, '/');
  char *base;
  if (dot && (!slash || dot > slash) &&
      (g_ascii_strcasecmp(dot, ".png") == 0 || g_ascii_strcasecmp(dot, ".jpg") == 0 ||
       g_ascii_strcasecmp(dot, ".jpeg") == 0 || g_ascii_strcasecmp(dot, ".webp") == 0 ||
       g_ascii_strcasecmp(dot, ".bmp") == 0 || g_ascii_strcasecmp(dot, ".tiff") == 0 ||
       g_ascii_strcasecmp(dot, ".tif") == 0))
    base = g_strndup(name, (gsize) (dot - name));
  else
    base = g_strdup(name);

  char *out = g_strdup_printf("%s.%s", base, kp_export_format_extension(format));
  g_free(base);
  return out;
}

static void
export_format_changed(GObject *dropdown, GParamSpec *pspec, gpointer user_data)
{
  (void) pspec;
  KpExportState *state = (KpExportState *) user_data;
  KpExportFormat format = export_current_format(state);

  gboolean lossy = format != KP_EXPORT_PNG;
  gtk_widget_set_sensitive(state->quality_row, lossy);
  /* setting the scale re-fires its handler with the same remembered
   * value, which just re-schedules the refresh this handler also does */
  gtk_range_set_value(GTK_RANGE(state->quality_scale),
                      export_quality_for(state->self, format));
  char *text = g_strdup_printf("%d", export_quality_for(state->self, format));
  gtk_label_set_text(GTK_LABEL(state->quality_value), text);
  g_free(text);

  gtk_widget_set_visible(state->palette_section, format == KP_EXPORT_PNGQUANT);

  const char *current = gtk_editable_get_text(GTK_EDITABLE(state->filename));
  char *adjusted = export_filename_for(current, format);
  gtk_editable_set_text(GTK_EDITABLE(state->filename), adjusted);
  g_free(adjusted);
  (void) dropdown;

  export_schedule_refresh(state);
}

static void
export_quality_changed(GtkRange *range, gpointer user_data)
{
  KpExportState *state = (KpExportState *) user_data;
  int quality = (int) gtk_range_get_value(range);
  export_set_quality(state->self, export_current_format(state), quality);

  char *text = g_strdup_printf("%d", quality);
  gtk_label_set_text(GTK_LABEL(state->quality_value), text);
  g_free(text);

  export_schedule_refresh(state);
}

static void
export_save_clicked(GtkButton *button, gpointer user_data)
{
  (void) button;
  KpExportState *state = (KpExportState *) user_data;
  KpWindow *self = state->self;
  if (!state->bytes)
    return;

  const char *name = gtk_editable_get_text(GTK_EDITABLE(state->filename));
  if (!name || !*name)
    name = "untitled";
  char *filename = export_filename_for(name, export_current_format(state));
  char *path = g_build_filename(state->folder ? state->folder : g_get_home_dir(),
                                filename, NULL);
  g_free(filename);

  /* The preview bytes are the file: written verbatim, palette edits
   * included, so what was previewed is what lands on disk. */
  GError *error = NULL;
  gsize len = 0;
  const void *data = g_bytes_get_data(state->bytes, &len);
  if (!g_file_set_contents(path, data, (gssize) len, &error)) {
    char *toast = g_strdup_printf(_("Could not save %s: %s"), path,
                                  error ? error->message : "");
    adw_toast_overlay_add_toast(self->toasts, adw_toast_new(toast));
    g_clear_error(&error);
    g_free(path);
    return;
  }

  char *toast = g_strdup_printf(_("Saved %s"), path);
  adw_toast_overlay_add_toast(self->toasts, adw_toast_new(toast));
  g_free(toast);

  kp_document_set_path(self->doc, path);
  kp_document_set_modified(self->doc, FALSE);
  update_title(self);

  state->saved = TRUE;
  GtkWidget *dialog = state->dialog;
  g_free(path);
  adw_dialog_close(ADW_DIALOG(dialog));

  /* may destroy the window: last thing touched */
  if (self->pending && !kp_document_is_modified(self->doc))
    continue_pending(self);
}

/* Closing without saving drops an operation that was waiting on this
 * save (the old file dialog's dismiss did the same), instead of letting
 * a later unrelated save resume it. */
static void
export_dialog_closed(AdwDialog *dialog, gpointer user_data)
{
  (void) dialog;
  KpExportState *state = (KpExportState *) user_data;
  if (!state->saved)
    state->self->pending = PENDING_NONE;
}

static void
export_cancel_clicked(GtkButton *button, gpointer user_data)
{
  (void) user_data;
  GtkWidget *dialog = gtk_widget_get_ancestor(GTK_WIDGET(button), ADW_TYPE_DIALOG);
  if (dialog)
    adw_dialog_close(ADW_DIALOG(dialog));
}

static void
export_folder_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
  KpExportState *state = (KpExportState *) user_data;
  GtkFileDialog *dialog = GTK_FILE_DIALOG(source);

  GError *error = NULL;
  GFile *file = gtk_file_dialog_select_folder_finish(dialog, result, &error);
  if (file) {
    g_free(state->folder);
    state->folder = g_file_get_path(file);
    gtk_label_set_text(GTK_LABEL(state->folder_label), state->folder);
    g_object_unref(file);
  }
  g_clear_error(&error);
  g_object_unref(state->dialog);   /* the reference taken in export_folder_clicked */
}

static void
export_folder_clicked(GtkButton *button, gpointer user_data)
{
  (void) button;
  KpExportState *state = (KpExportState *) user_data;

  GtkFileDialog *dialog = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dialog, _("Save Image In"));
  gtk_file_dialog_set_modal(dialog, TRUE);
  if (state->folder)
    gtk_file_dialog_set_initial_folder(dialog, g_file_new_for_path(state->folder));

  /* keep the export dialog (and its state) alive until the callback */
  g_object_ref(state->dialog);
  gtk_file_dialog_select_folder(dialog, GTK_WINDOW(state->self), NULL,
                                export_folder_finished, state);
  g_object_unref(dialog);
}

static void
action_save_as(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  KpExportState *state = g_new0(KpExportState, 1);
  state->self = self;

  const char *doc_path = kp_document_path(self->doc);
  if (doc_path) {
    char *dir = g_path_get_dirname(doc_path);
    state->folder = dir;
  } else {
    state->folder = g_strdup(g_get_home_dir());
  }

  AdwDialog *dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, _("Save Image"));
  adw_dialog_set_content_width(dialog, 560);
  state->dialog = GTK_WIDGET(dialog);
  g_object_set_data_full(G_OBJECT(state->dialog), "kp-export-state", state,
                         (GDestroyNotify) export_state_free);
  g_signal_connect(dialog, "closed", G_CALLBACK(export_dialog_closed), state);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 18);
  gtk_widget_set_margin_end(box, 18);
  gtk_widget_set_margin_top(box, 18);
  gtk_widget_set_margin_bottom(box, 18);

  /* file name + folder */
  GtkWidget *filename = gtk_entry_new();
  gtk_widget_set_name(filename, "kp-export-filename");
  gtk_editable_set_text(GTK_EDITABLE(filename),
                        doc_path ? kp_document_display_name(self->doc) : "untitled.png");
  gtk_widget_set_hexpand(filename, TRUE);
  g_signal_connect(filename, "activate", G_CALLBACK(export_save_clicked), state);
  state->filename = filename;

  GtkWidget *folder_label = gtk_label_new(state->folder);
  gtk_widget_set_name(folder_label, "kp-export-folder-label");
  gtk_label_set_ellipsize(GTK_LABEL(folder_label), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(folder_label, TRUE);
  state->folder_label = folder_label;

  GtkWidget *folder_button = gtk_button_new_with_label(_("Folder…"));
  gtk_widget_set_name(folder_button, "kp-export-folder-button");
  g_signal_connect(folder_button, "clicked", G_CALLBACK(export_folder_clicked), state);

  GtkWidget *name_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(name_row), gtk_label_new(_("File name")));
  gtk_box_append(GTK_BOX(name_row), filename);
  GtkWidget *folder_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(folder_row), folder_label);
  gtk_box_append(GTK_BOX(folder_row), folder_button);

  /* format, from what this system can actually encode */
  const struct { KpExportFormat format; const char *label; } choices[] = {
    { KP_EXPORT_PNG,      N_("PNG (lossless)") },
    { KP_EXPORT_JPEG,     N_("JPEG") },
    { KP_EXPORT_WEBP,     N_("WebP") },
    { KP_EXPORT_PNGQUANT, N_("PNG (compressed, pngquant)") },
  };
  GPtrArray *labels = g_ptr_array_new();
  for (guint i = 0; i < G_N_ELEMENTS(choices); i++) {
    if (kp_export_format_available(choices[i].format)) {
      state->formats[state->n_formats++] = choices[i].format;
      g_ptr_array_add(labels, (gpointer) _(choices[i].label));
    }
  }
  g_ptr_array_add(labels, NULL);
  GtkWidget *dropdown = gtk_drop_down_new_from_strings((const char * const *) labels->pdata);
  g_ptr_array_free(labels, TRUE);
  gtk_widget_set_name(dropdown, "kp-export-format");
  gtk_widget_set_hexpand(dropdown, TRUE);

  KpExportFormat initial = KP_EXPORT_PNG;
  if (doc_path)
    kp_export_format_for_path(doc_path, &initial);
  guint initial_index = 0;
  for (guint i = 0; i < state->n_formats; i++)
    if (state->formats[i] == initial)
      initial_index = i;
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dropdown), initial_index);
  state->format_dropdown = dropdown;

  GtkWidget *format_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(format_row), gtk_label_new(_("Format")));
  gtk_box_append(GTK_BOX(format_row), dropdown);

  /* quality (irrelevant for lossless PNG, insensitive there) */
  GtkWidget *quality_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
  gtk_widget_set_name(quality_scale, "kp-export-quality");
  gtk_widget_set_hexpand(quality_scale, TRUE);
  gtk_range_set_value(GTK_RANGE(quality_scale),
                      export_quality_for(self, state->formats[initial_index]));
  state->quality_scale = quality_scale;

  GtkWidget *quality_value = gtk_label_new(NULL);
  gtk_widget_set_name(quality_value, "kp-export-quality-value");
  state->quality_value = quality_value;

  GtkWidget *quality_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_name(quality_row, "kp-export-quality-row");
  gtk_box_append(GTK_BOX(quality_row), gtk_label_new(_("Quality")));
  gtk_box_append(GTK_BOX(quality_row), quality_scale);
  gtk_box_append(GTK_BOX(quality_row), quality_value);
  state->quality_row = quality_row;
  gtk_widget_set_sensitive(quality_row, state->formats[initial_index] != KP_EXPORT_PNG);

  /* preview + size */
  GtkWidget *preview = gtk_picture_new();
  gtk_widget_set_name(preview, "kp-export-preview");
  gtk_widget_add_css_class(preview, "kpaint-checker");
  gtk_picture_set_content_fit(GTK_PICTURE(preview), GTK_CONTENT_FIT_CONTAIN);
  gtk_widget_set_size_request(preview, 480, 200);
  gtk_widget_set_hexpand(preview, TRUE);
  state->preview = preview;

  GtkWidget *size_label = gtk_label_new(NULL);
  gtk_widget_set_name(size_label, "kp-export-size");
  gtk_widget_add_css_class(size_label, "dim-label");
  state->size_label = size_label;

  /* pngquant palette editing */
  GtkWidget *palette_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_name(palette_section, "kp-export-palette-section");
  gtk_box_append(GTK_BOX(palette_section),
                 gtk_label_new(_("Palette — editing a colour keeps the file size:")));
  GtkWidget *palette_flow = gtk_flow_box_new();
  gtk_widget_set_name(palette_flow, "kp-export-palette");
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(palette_flow), 16);
  gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(palette_flow), GTK_SELECTION_NONE);
  GtkWidget *palette_scroll = gtk_scrolled_window_new();
  gtk_widget_set_size_request(palette_scroll, -1, 110);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(palette_scroll), palette_flow);
  gtk_box_append(GTK_BOX(palette_section), palette_scroll);
  gtk_widget_set_visible(palette_section,
                         state->formats[initial_index] == KP_EXPORT_PNGQUANT);
  state->palette_section = palette_section;
  state->palette_flow = palette_flow;

  GtkWidget *cancel = gtk_button_new_with_label(_("Cancel"));
  g_signal_connect(cancel, "clicked", G_CALLBACK(export_cancel_clicked), state);
  GtkWidget *save = gtk_button_new_with_label(_("Save"));
  gtk_widget_set_name(save, "kp-export-save");
  gtk_widget_add_css_class(save, "suggested-action");
  g_signal_connect(save, "clicked", G_CALLBACK(export_save_clicked), state);
  state->save_button = save;

  GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(buttons, GTK_ALIGN_END);
  gtk_box_append(GTK_BOX(buttons), cancel);
  gtk_box_append(GTK_BOX(buttons), save);

  gtk_box_append(GTK_BOX(box), name_row);
  gtk_box_append(GTK_BOX(box), folder_row);
  gtk_box_append(GTK_BOX(box), format_row);
  gtk_box_append(GTK_BOX(box), quality_row);
  gtk_box_append(GTK_BOX(box), preview);
  gtk_box_append(GTK_BOX(box), size_label);
  gtk_box_append(GTK_BOX(box), palette_section);
  gtk_box_append(GTK_BOX(box), buttons);
  adw_dialog_set_child(dialog, box);

  g_signal_connect(dropdown, "notify::selected", G_CALLBACK(export_format_changed), state);
  g_signal_connect(quality_scale, "value-changed", G_CALLBACK(export_quality_changed), state);
  {
    char *text = g_strdup_printf("%d", export_quality_for(self, state->formats[initial_index]));
    gtk_label_set_text(GTK_LABEL(quality_value), text);
    g_free(text);
  }

  adw_dialog_present(dialog, GTK_WIDGET(self));
  export_refresh(state);
}

/* Ctrl+S: save to the document's own path at the remembered quality
 * for that path's format (pngquant is export-dialog only; a .png path
 * always means the lossless PNG). Other formats keep kp_document_save. */
static gboolean
save_document_to(KpWindow *self, const char *path, GError **error)
{
  settle(self, NULL);            /* the file gets what is on screen */

  KpExportFormat format;
  if (kp_export_format_for_path(path, &format) && kp_export_format_available(format)) {
    GBytes *bytes = NULL;
    if (!kp_export_encode(kp_document_image(self->doc), format,
                          export_quality_for(self, format), &bytes, error))
      return FALSE;
    gsize len = 0;
    const void *data = g_bytes_get_data(bytes, &len);
    gboolean ok = g_file_set_contents(path, data, (gssize) len, error);
    g_bytes_unref(bytes);
    if (ok) {
      kp_document_set_path(self->doc, path);
      kp_document_set_modified(self->doc, FALSE);
    }
    return ok;
  }

  return kp_document_save(self->doc, path, error);
}

static void
action_save(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action;
  if (!kp_document_path(self->doc)) {
    action_save_as(action, param, user_data);
    return;
  }

  GError *error = NULL;
  if (!save_document_to(self, kp_document_path(self->doc), &error)) {
    adw_toast_overlay_add_toast(self->toasts,
                                adw_toast_new(g_strdup_printf(_("Could not save: %s"),
                                                               error ? error->message : "")));
    g_clear_error(&error);
  } else {
    adw_toast_overlay_add_toast(self->toasts, adw_toast_new(_("Saved")));
  }
  update_title(self);

  if (self->pending && !kp_document_is_modified(self->doc))
    continue_pending(self);            /* may destroy the window: last thing we touch */
}

/* Undo/redo. A whole-image command (crop, resize, rotate) swaps the KpImage*
 * itself, so the document and the canvas have to be re-pointed at whatever the
 * swap left in the slot - the history owns the other generation. */
static void
history_step(KpWindow *self, gboolean redo)
{
  /* A text box is characters, not pixels yet. The first undo lands it (and
   * makes it undoable as "Add Text"), the next one takes it back - the same
   * shape as the floating-selection case below, and the reason neither one is
   * simply thrown away. */
  if (kp_canvas_has_text(self->canvas)) {
    kp_canvas_commit_text(self->canvas);
    update_status(self);
    update_title(self);
    return;
  }

  /* A floating selection is pixels held above the canvas, with a hole where
   * they came from. Undo does not throw them away: the first undo puts them
   * down, the next one takes that back. Anything else either strands the
   * pixels or silently eats a paste. */
  if (kp_canvas_has_floating(self->canvas)) {
    settle(self, NULL);
    kp_canvas_set_selection(self->canvas, kp_rect_empty());
    update_status(self);
    update_title(self);
    return;
  }

  KpImage *current = kp_document_image(self->doc);
  gboolean ok = redo ? kp_history_redo(self->history, &current)
                     : kp_history_undo(self->history, &current);
  if (!ok)
    return;

  if (current != kp_document_image(self->doc)) {
    kp_document_adopt_image(self->doc, current);
    kp_canvas_set_image(self->canvas, current);   /* re-sizes the scroll area */
  }

  /* A paste selects its own rectangle. Once that paste has been undone - or
   * is about to be redone - the rectangle frames nothing, and an outline over
   * empty canvas reads as a mark the operation left behind. */
  if (self->has_paste_rect && kp_canvas_has_selection(self->canvas) &&
      kp_canvas_get_selection(self->canvas).x == self->paste_rect.x &&
      kp_canvas_get_selection(self->canvas).y == self->paste_rect.y &&
      kp_canvas_get_selection(self->canvas).w == self->paste_rect.w &&
      kp_canvas_get_selection(self->canvas).h == self->paste_rect.h)
    kp_canvas_set_selection(self->canvas, kp_rect_empty());
  self->has_paste_rect = FALSE;

  gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  update_status(self);
  update_title(self);
}

static void
action_undo(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  history_step(KP_WINDOW(user_data), FALSE);
}

static void
action_redo(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  history_step(KP_WINDOW(user_data), TRUE);
}


/* ------------------------------------------------------------ selection */

static KpRect
image_rect(KpWindow *self)
{
  KpImage *img = kp_document_image(self->doc);
  return (KpRect){ 0, 0, kp_image_width(img), kp_image_height(img) };
}

static KpRect
clipped_selection(KpWindow *self)
{
  return kp_rect_intersect(kp_canvas_get_selection(self->canvas), image_rect(self));
}

static void
set_action_enabled(KpWindow *self, const char *name, gboolean enabled)
{
  GAction *a = g_action_map_lookup_action(G_ACTION_MAP(self), name);
  if (G_IS_SIMPLE_ACTION(a))
    g_simple_action_set_enabled(G_SIMPLE_ACTION(a), enabled);
}

static void
on_selection_changed(KpCanvas *canvas, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  gboolean has = kp_canvas_has_selection(canvas);

  /* KolourPaint greys these out rather than answering "nothing is selected". */
  set_action_enabled(self, "deselect", has);
  set_action_enabled(self, "copy", has);
  set_action_enabled(self, "cut", has);
  set_action_enabled(self, "delete-selection", has);
  set_action_enabled(self, "crop", has);

  /* kpDocument::setSelection() asks kpDocumentEnvironment::switchToCompatibleTool()
   * to put the document's selection in a tool that can do something with it -
   * slotToolRectSelection() and friends - unless a selection tool is already
   * active. That is why Ctrl+A in KolourPaint lands you in the Selection tool:
   * it is not the shortcut that switches, it is the selection appearing. Doing
   * it here rather than in each caller is what makes it true for Ctrl+A, a
   * paste and everything added later. */
  if (has) {
    KpTool *tool = kp_canvas_get_tool(canvas);
    if (tool && strcmp(tool->id, "select") != 0) {
      GAction *switch_to = g_action_map_lookup_action(G_ACTION_MAP(self), "tool");
      if (switch_to)
        g_action_activate(switch_to, g_variant_new_string("select"));
    }
  }

  update_status(self);
}

/* The selection tool's right-button menu (KolourPaint's
 * selectionToolRMBMenu): the transforms and clipboard acts that apply
 * to the selection, bound to the same win.* actions as the menus, so
 * they act on the selection exactly as the menu-bar entries now do. */
/* A canvas-edge handle drag ended: place the image at (dx, dy) in the
 * new bounds as one undo step. A selection rides along with its pixels:
 * settling first lands any floating pixmap, then the rect shifts by the
 * same offset (or clears if it lands wholly outside the new canvas). */
static void
on_canvas_resized(KpCanvas *canvas, gint dx, gint dy, gint w, gint h, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) canvas;

  settle(self, NULL);

  gboolean has_selection = kp_canvas_has_selection(self->canvas);
  KpRect sel = has_selection ? kp_canvas_get_selection(self->canvas) : kp_rect_empty();

  KpImage *next = kp_image_resized_at(kp_document_image(self->doc), w, h, dx, dy);
  if (!next)
    return;
  apply_image_command(self, next, _("Resize Canvas"));

  if (has_selection) {
    KpRect shifted = { sel.x + dx, sel.y + dy, sel.w, sel.h };
    gboolean inside = kp_rect_valid((KpRect){ 0, 0, w, h }) &&
                      kp_rect_valid(kp_rect_intersect(shifted, (KpRect){ 0, 0, w, h }));
    kp_canvas_set_selection(self->canvas, inside ? shifted : kp_rect_empty());
  }
}

static void
on_selection_context_menu(KpCanvas *canvas, double x, double y, gpointer user_data)
{
  (void) user_data;

  GMenu *menu = g_menu_new();
  g_menu_append(menu, _("Cut"),                 "win.cut");
  g_menu_append(menu, _("Copy"),                "win.copy");
  g_menu_append(menu, _("Delete Selection"),    "win.delete-selection");
  g_menu_append(menu, _("Deselect"),            "win.deselect");
  g_menu_append(menu, _("Crop To Selection"),   "win.crop");
  g_menu_append(menu, _("Flip Horizontally"),   "win.flip::h");
  g_menu_append(menu, _("Flip Vertically"),     "win.flip::v");
  g_menu_append(menu, _("Rotate 90°"),          "win.rotate-90");
  g_menu_append(menu, _("Rotate 180°"),         "win.rotate-180");
  g_menu_append(menu, _("Rotate 270°"),         "win.rotate-270");
  g_menu_append(menu, _("Rotate…"),             "win.rotate-dialog");
  g_menu_append(menu, _("Skew…"),               "win.skew");
  g_menu_append(menu, _("Invert Colors"),       "win.invert");

  /* One menu at a time: a popdown leaves the popover parented to the
   * canvas, so the previous one is unparented (which drops the parent's
   * reference and finalizes it) before the new one is made. */
  for (GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(canvas)); child; ) {
    GtkWidget *next = gtk_widget_get_next_sibling(child);
    if (GTK_IS_POPOVER_MENU(child)) {
      gtk_popover_popdown(GTK_POPOVER(child));
      gtk_widget_unparent(child);
    }
    child = next;
  }

  GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(menu));
  g_object_unref(menu);
  /* set_parent takes the floating reference; the canvas owns the popover
   * from here, so there is nothing of ours left to unref. */
  gtk_widget_set_parent(pop, GTK_WIDGET(canvas));
  GdkRectangle point = { (int) x, (int) y, 1, 1 };
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &point);
  gtk_popover_popup(GTK_POPOVER(pop));
}

static void
action_select_all(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  /* Nothing to switch to here: on_selection_changed follows
   * kpDocument::setSelection and lands the selection in the Selection tool. */
  kp_canvas_set_selection(self->canvas, image_rect(self));
}

static void
action_deselect(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;
  settle(self, NULL);              /* the pixels land where they are */
  kp_canvas_set_selection(self->canvas, kp_rect_empty());
}

/* Fill the selection with transparency and record it as one undo step. */
static void
clear_selection(KpWindow *self, const char *name)
{
  /* Delete/Cut on a floating selection throws its pixels away - the hole they
   * were lifted out of is already in the image. */
  if (kp_canvas_has_floating(self->canvas)) {
    kp_canvas_set_floating(self->canvas, NULL, NULL);
    kp_document_set_modified(self->doc, TRUE);
    update_status(self);
    update_title(self);
    return;
  }

  KpRect r = clipped_selection(self);
  if (!kp_rect_valid(r))
    return;

  KpImage *img = kp_document_image(self->doc);
  guint32 *before = kp_image_region_get(img, r);
  kp_image_fill_rect(img, r, KP_COLOR_TRANSPARENT);
  guint32 *after = kp_image_region_get(img, r);

  push_history(self, kp_command_region_new(name, r, before, after));
  g_free(before);
  g_free(after);

  /* KolourPaint's Delete/Cut destroy the selection, ants and all: afterwards
   * nothing is selected, and Copy/Cut/Crop grey themselves out again. */
  kp_canvas_set_selection(self->canvas, kp_rect_empty());

  gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  update_status(self);
  update_title(self);
}

static void
action_delete_selection(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;
  clear_selection(self, _("Delete Selection"));
}

/* ------------------------------------------------------------- clipboard */

static void
action_copy(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  KpRect r = clipped_selection(self);
  if (!kp_rect_valid(r))
    return;

  /* With a floating selection the image has a hole where the pixels are, so
   * copy the pixels themselves rather than what is on the canvas. */
  KpImage *src = kp_canvas_peek_floating(self->canvas);
  GdkPixbuf *pb = src ? kp_document_pixbuf_from_region(src, (KpRect){ 0, 0, kp_image_width(src),
                                                                      kp_image_height(src) })
                      : kp_document_pixbuf_from_region(kp_document_image(self->doc), r);
  if (!pb) {
    adw_toast_overlay_add_toast(self->toasts, adw_toast_new(_("Nothing to copy")));
    return;
  }

  /* PNG bytes, not a texture. With a texture, image/png is only answerable
   * through the X11 selection, and reading our own clipboard back then races
   * the target list: the paste silently does nothing ("No compatible transfer
   * format found"). A provider that advertises image/png itself is served in
   * process, and other applications still get PNG. */
  GMemoryOutputStream *out = G_MEMORY_OUTPUT_STREAM(g_memory_output_stream_new_resizable());
  GError *error = NULL;
  /* the stream has to be closed before its buffer can be handed over */
  if (!(gdk_pixbuf_save_to_stream(pb, G_OUTPUT_STREAM(out), "png", NULL, &error, NULL) &&
        g_output_stream_close(G_OUTPUT_STREAM(out), NULL, &error))) {
    char *msg = g_strdup_printf(_("Copy failed: %s"), error->message);
    adw_toast_overlay_add_toast(self->toasts, adw_toast_new(msg));
    g_free(msg);
    g_clear_error(&error);
    g_object_unref(G_OBJECT(out));
    g_object_unref(pb);
    return;
  }

  /* Remember what we copied, for the paste below should the selection be
   * taken away from us in the meantime. */
  if (self->last_copy)
    kp_image_free(self->last_copy);
  self->last_copy = kp_document_image_from_pixbuf(pb);

  GBytes *png = g_memory_output_stream_steal_as_bytes(out);   /* the buffer moves into the bytes */
  GdkContentProvider *content = gdk_content_provider_new_for_bytes("image/png", png);
  gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(self->canvas)), content);
  g_object_unref(content);
  g_bytes_unref(png);
  g_object_unref(G_OBJECT(out));

  g_object_unref(pb);
}

/* Paste is a three-stage async chain, and the middle stage is the reason the
 * app used to look "not responding" on Ctrl+V: gdk_pixbuf_new_from_stream()
 * reads synchronously, but the clipboard stream is fed by the very main loop
 * the callback runs in - so it blocked forever waiting for data that could only
 * arrive on the blocked thread. The async loader is the fix.
 *
 * Each stage holds a reference to the window, since the clipboard can answer
 * after the window is gone. */

/* Where a paste lands: the top-left of the part of the canvas you are looking
 * at, the way KolourPaint's calcUsefulPasteRect works, rather than always the
 * corner of the image. */
static KpPoint
paste_origin(KpWindow *self, int w, int h)
{
  double zoom = kp_canvas_get_zoom(self->canvas);
  if (zoom <= 0.0)
    zoom = 1.0;

  GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(self->scrolled));
  GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scrolled));

  int x = ha ? (int) lround(gtk_adjustment_get_value(ha) / zoom) : 0;
  int y = va ? (int) lround(gtk_adjustment_get_value(va) / zoom) : 0;

  return (KpPoint){ CLAMP(x, 0, MAX(0, kp_document_width(self->doc) - w)),
                    CLAMP(y, 0, MAX(0, kp_document_height(self->doc) - h)) };
}

static void
paste_image(KpWindow *self, KpImage *clip)
{
  int cw = kp_image_width(clip), ch = kp_image_height(clip);

  /* A clipboard image bigger than the canvas used to be cut off at the edge.
   * KolourPaint grows the canvas instead - "no annoying dialog necessary" -
   * as its own undoable step, so undo takes the canvas back first. */
  if (cw > kp_document_width(self->doc) || ch > kp_document_height(self->doc)) {
    apply_image_command(self,
                        kp_image_extended(kp_document_image(self->doc),
                                          MAX(cw, kp_document_width(self->doc)),
                                          MAX(ch, kp_document_height(self->doc))),
                        _("Resize Image"));
  }

  KpPoint at = paste_origin(self, cw, ch);
  KpRect sel = { at.x, at.y, cw, ch };

  /* KolourPaint's paste does not write into the image at all: the clipboard
   * becomes a floating selection sitting above the canvas. That is what lets
   * you drag a paste around without rubbing a hole in whatever it passes over,
   * and it lands (as one undoable step) when you deselect, crop, save or run an
   * effect over it. */
  kp_canvas_set_selection(self->canvas, sel);
  kp_canvas_set_floating(self->canvas, clip, _("Paste"));   /* canvas owns it now */
  self->paste_rect = sel;
  self->has_paste_rect = TRUE;
  kp_document_set_modified(self->doc, TRUE);

  /* An outline you cannot drag is decoration. on_selection_changed switches to
   * the select tool, as it does for any selection that appears. */

  gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  update_status(self);
  update_title(self);
}

/* A read in flight holds a reference to the window, so finalize would never run
 * to cancel it: cancel on destroy instead, which is also when the paste stops
 * making any sense. */
static void
on_window_destroy(GtkWidget *widget, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) widget;

  /* The preview writes straight into the document, so a dialog left open over a
   * dying window would restore pixels into an image that is about to be freed. */
  if (self->effects_dialog) {
    adw_dialog_close(self->effects_dialog);
    self->effects_dialog = NULL;
  }

  if (self->cancellable)
    g_cancellable_cancel(self->cancellable);
}

static void
clipboard_pixbuf_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  GError *error = NULL;
  (void) source;

  GdkPixbuf *pb = gdk_pixbuf_new_from_stream_finish(res, &error);
  g_clear_object(&self->paste_stream);       /* the stream from stage one */

  KpImage *clip = pb ? kp_document_image_from_pixbuf(pb) : NULL;
  g_clear_object(&pb);

  if (!clip) {
    if (self->last_copy) {
      paste_image(self, kp_image_copy(self->last_copy));
      g_clear_error(&error);
      g_object_unref(self);
      return;
    }
    adw_toast_overlay_add_toast(self->toasts,
                                adw_toast_new(_("The clipboard does not hold an image")));
    g_clear_error(&error);
    g_object_unref(self);
    return;
  }

  paste_image(self, clip);
  g_clear_error(&error);
  g_object_unref(self);
}

static void
clipboard_stream_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  GError *error = NULL;

  const char *mime_type = NULL;              /* owned by the result */
  GInputStream *stream = gdk_clipboard_read_finish(GDK_CLIPBOARD(source), res, &mime_type, &error);
  if (!stream) {
    /* Nothing came back. If we copied something in this window, use it: the
     * selection may have been taken over by a clipboard manager (which often
     * keeps text but drops images), and a paste that silently does nothing is
     * worse than one that repeats what the user just copied. */
    if (self->last_copy) {
      paste_image(self, kp_image_copy(self->last_copy));
      g_clear_error(&error);
      g_object_unref(self);
      return;
    }
    if (error && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
      char *msg = g_strdup_printf(_("Paste failed: %s"), error->message);
      adw_toast_overlay_add_toast(self->toasts, adw_toast_new(msg));
      g_free(msg);
    }
    g_clear_error(&error);
    g_object_unref(self);
    return;
  }

  self->paste_stream = stream;               /* held until the decode finishes */
  gdk_pixbuf_new_from_stream_async(stream, self->cancellable, clipboard_pixbuf_ready, self);
}

static void
action_paste(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  static const char *png_types[] = { "image/png", NULL };

  GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(self->canvas));
  g_object_ref(self);
  gdk_clipboard_read_async(clipboard, png_types, G_PRIORITY_DEFAULT,
                           self->cancellable, clipboard_stream_ready, self);
}

static void
action_cut(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) param;
  action_copy(action, param, self);
  clear_selection(self, _("Cut"));
}

/* --------------------------------------------------------- image actions */

/* Crop, resize and rotate change the canvas size, so they swap the whole image
 * and the history keeps the displaced generation (kp_command_image_new). */
static void
apply_image_command(KpWindow *self, KpImage *next, const char *name)
{
  if (!next)
    return;

  /* Crop, resize, rotate and flip work on the whole image, so the floating
   * pixels have to be part of it first. */
  settle(self, NULL);

  push_history(self, kp_command_image_new(name, kp_document_image(self->doc)));
  kp_document_adopt_image(self->doc, next);
  kp_canvas_set_image(self->canvas, next);

  /* the old selection no longer lines up with the new canvas */
  kp_canvas_set_selection(self->canvas, kp_rect_empty());

  update_status(self);
  update_title(self);
}

static void
action_crop(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  KpRect r = clipped_selection(self);
  if (!kp_rect_valid(r))
    return;

  apply_image_command(self, kp_image_extract(kp_document_image(self->doc), r),
                      _("Crop To Selection"));
}

/* ----------------------------------------------------- selection transforms
 *
 * KolourPaint's transform commands (kpTransformFlip/Rotate/SkewCommand)
 * act on the selection's own pixmap when there is a selection - the
 * pixels are lifted out of the image, transformed, and held above the
 * canvas at the new rectangle (about the old centre, Times2 arithmetic
 * theirs), so the image around the selection is never touched: the
 * transformed pixmap's transparent corners show it, landing composites
 * over it, and dragging the selection away leaves it standing. The
 * earlier version here baked the result into the image over the union
 * of old and new rects, which deleted the old rect's area outright and
 * baked the surrounding pixels inside the new rect into the selection.
 *
 * Undo follows the floating-selection shape that already exists for a
 * move: transforming a border-only selection punches the hole as one
 * region command, landing (deselect/settle) is the merge command, and
 * the window's history_step settles a floating selection before it will
 * undo, so reverting takes those steps in order. Transforming an
 * already-floating selection replaces its pixmap, like a resize-handle
 * drag does, and records nothing until it lands. */
static KpRect
centred_on_rect(KpRect around, int w, int h)
{
  return (KpRect){ (2 * around.x + around.w - w) / 2,
                   (2 * around.y + around.h - h) / 2, w, h };
}

/* The selection's pixmap: the floating pixels when there are any, else
 * the rect's pixels lifted out of the image. *centre_rect is the rect
 * the new one is centred on; *was_floating says the hole is already in
 * the image and recorded. */
static gboolean
selection_pixmap(KpWindow *self, KpImage **out, KpRect *centre_rect, gboolean *was_floating)
{
  kp_canvas_commit_text(self->canvas);   /* text is pixels held above, too */

  KpImage *floating = kp_canvas_peek_floating(self->canvas);
  if (floating) {
    *out = kp_image_copy(floating);
    *centre_rect = kp_canvas_get_selection(self->canvas);
    *was_floating = TRUE;
    return TRUE;
  }

  KpRect r = clipped_selection(self);
  if (!kp_rect_valid(r))
    return FALSE;
  *out = kp_image_extract(kp_document_image(self->doc), r);
  *centre_rect = r;
  *was_floating = FALSE;
  return TRUE;
}

static void
apply_selection_transform(KpWindow *self, const char *name, KpImage *transformed,
                          KpRect new_rect, gboolean was_floating, KpRect old_rect)
{
  if (!transformed)
    return;

  if (was_floating) {
    kp_image_free(kp_canvas_take_floating(self->canvas));   /* replaced below */
    kp_document_set_modified(self->doc, TRUE);
  } else {
    KpImage *img = kp_document_image(self->doc);
    guint32 *before = kp_image_region_get(img, old_rect);
    kp_image_fill_rect(img, old_rect, KP_COLOR_TRANSPARENT);   /* the hole */
    guint32 *after = kp_image_region_get(img, old_rect);
    push_history(self, kp_command_region_new(name, old_rect, before, after));
    g_free(before);
    g_free(after);
  }

  /* Selection first: setting it merges any floating pixels, and by now
   * there are none. Then the transformed pixmap floats at the new rect. */
  kp_canvas_set_selection(self->canvas, new_rect);
  kp_canvas_set_floating(self->canvas, transformed, name);   /* canvas owns it */

  gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  update_status(self);
  update_title(self);
}

static void
action_flip(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action;

  gboolean horizontal = g_strcmp0(g_variant_get_string(param, NULL), "v") != 0;

  KpImage *sel = NULL;
  KpRect r;
  gboolean was_floating;
  if (kp_canvas_has_selection(self->canvas) &&
      selection_pixmap(self, &sel, &r, &was_floating)) {
    kp_image_flip(sel, horizontal);
    apply_selection_transform(self,
                              horizontal ? _("Flip Selection Horizontally")
                                         : _("Flip Selection Vertically"),
                              sel, r, was_floating, r);
    return;
  }

  KpImage *img = kp_document_image(self->doc);
  KpImage *before = kp_image_copy(img);   /* the history keeps the old orientation */
  kp_image_flip(img, horizontal);
  push_history(self,
                  kp_command_image_new(horizontal ? _("Flip Horizontally") : _("Flip Vertically"),
                                       before));

  gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  update_status(self);
  update_title(self);
}

/* Rotate by any angle, clockwise positive, on the selection when there
 * is one (about its centre, as the quarter turns always did) and on the
 * whole image otherwise. Quarter turns stay pixel-exact inside
 * kp_image_rotated_angle(). */
static void
rotate_by_degrees(KpWindow *self, double degrees)
{
  double normalized = fmod(fmod(degrees, 360.0) + 360.0, 360.0);
  if (fabs(normalized) < 1e-9)
    return;

  char name[64];
  if (fabs(normalized - 90.0) < 1e-9)
    g_snprintf(name, sizeof(name), "%s", _("Rotate 90°"));
  else if (fabs(normalized - 180.0) < 1e-9)
    g_snprintf(name, sizeof(name), "%s", _("Rotate 180°"));
  else if (fabs(normalized - 270.0) < 1e-9)
    g_snprintf(name, sizeof(name), "%s", _("Rotate 270°"));
  else
    g_snprintf(name, sizeof(name), _("Rotate %g°"), normalized);

  KpImage *sel = NULL;
  KpRect r;
  gboolean was_floating;
  if (kp_canvas_has_selection(self->canvas) &&
      selection_pixmap(self, &sel, &r, &was_floating)) {
    KpImage *rotated = kp_image_rotated_angle(sel, degrees);
    kp_image_free(sel);
    KpRect nr = centred_on_rect(r, kp_image_width(rotated), kp_image_height(rotated));
    char sel_name[96];
    g_snprintf(sel_name, sizeof(sel_name), _("Selection: %s"), name);
    apply_selection_transform(self, sel_name, rotated, nr, was_floating, r);
    return;
  }

  apply_image_command(self,
                      kp_image_rotated_angle(kp_document_image(self->doc), degrees), name);
}

/* The menu and accelerator paths reach a detailed name like
 * win.rotate::90 with a *string* target variant. win.rotate declares
 * an int32 parameter, so GLib refused those activations outright - the
 * menu items even came up insensitive - and only programmatic int32
 * activation (the tests) ever rotated. The quarter turns the menus
 * offer are therefore their own parameterless actions below; win.rotate
 * stays the typed entry point it always was. */
static double
rotate_param_degrees(GVariant *param)
{
  if (!param)
    return 0.0;
  if (g_variant_is_of_type(param, G_VARIANT_TYPE_INT32))
    return (double) g_variant_get_int32(param);
  if (g_variant_is_of_type(param, G_VARIANT_TYPE_DOUBLE))
    return g_variant_get_double(param);
  if (g_variant_is_of_type(param, G_VARIANT_TYPE_STRING)) {
    const char *s = g_variant_get_string(param, NULL);
    char *end = NULL;
    double v = g_ascii_strtod(s, &end);
    return (end != s) ? v : 0.0;
  }
  return 0.0;
}

static void
action_rotate(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action;
  rotate_by_degrees(KP_WINDOW(user_data), rotate_param_degrees(param));
}

static void
action_rotate_90(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  rotate_by_degrees(KP_WINDOW(user_data), 90.0);
}

static void
action_rotate_180(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  rotate_by_degrees(KP_WINDOW(user_data), 180.0);
}

static void
action_rotate_270(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  rotate_by_degrees(KP_WINDOW(user_data), 270.0);
}

/* Rotate... (kpTransformRotateDialog): a direction and either a preset
 * or a custom angle, remembered between openings. */
static gboolean rotate_last_clockwise = TRUE;
static int rotate_last_custom_angle = 0;

static void
rotate_custom_toggled(GtkCheckButton *button, gpointer user_data)
{
  GtkWidget *spin = GTK_WIDGET(user_data);
  gtk_widget_set_sensitive(spin, gtk_check_button_get_active(button));
}

static void
rotate_dialog_apply(GtkButton *button, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);

  GtkWidget *cw = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-cw"));
  GtkWidget *r90 = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-90"));
  GtkWidget *r180 = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-180"));
  GtkWidget *r270 = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-270"));
  GtkWidget *spin = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-angle"));

  gboolean clockwise = gtk_check_button_get_active(GTK_CHECK_BUTTON(cw));
  int base = gtk_check_button_get_active(GTK_CHECK_BUTTON(r90)) ? 90
           : gtk_check_button_get_active(GTK_CHECK_BUTTON(r180)) ? 180
           : gtk_check_button_get_active(GTK_CHECK_BUTTON(r270)) ? 270
           : (int) gtk_spin_button_get_value(GTK_SPIN_BUTTON(spin));

  rotate_last_clockwise = clockwise;
  rotate_last_custom_angle = (int) gtk_spin_button_get_value(GTK_SPIN_BUTTON(spin));

  GtkWidget *dialog = gtk_widget_get_ancestor(GTK_WIDGET(button), ADW_TYPE_DIALOG);
  if (dialog)
    adw_dialog_close(ADW_DIALOG(dialog));

  rotate_by_degrees(self, clockwise ? base : -base);
}

static void
action_rotate_dialog(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  AdwDialog *dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, kp_canvas_has_selection(self->canvas)
                                 ? _("Rotate Selection") : _("Rotate Image"));

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 18);
  gtk_widget_set_margin_end(box, 18);
  gtk_widget_set_margin_top(box, 18);
  gtk_widget_set_margin_bottom(box, 18);

  GtkWidget *cw = gtk_check_button_new_with_label(_("Clockwise"));
  gtk_widget_set_name(cw, "kp-rotate-cw");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(cw), rotate_last_clockwise);
  GtkWidget *ccw = gtk_check_button_new_with_label(_("Counterclockwise"));
  gtk_widget_set_name(ccw, "kp-rotate-ccw");
  gtk_check_button_set_group(GTK_CHECK_BUTTON(ccw), GTK_CHECK_BUTTON(cw));
  gtk_check_button_set_active(GTK_CHECK_BUTTON(ccw), !rotate_last_clockwise);

  GtkWidget *r90 = gtk_check_button_new_with_label(_("90 degrees"));
  gtk_widget_set_name(r90, "kp-rotate-90");
  GtkWidget *r180 = gtk_check_button_new_with_label(_("180 degrees"));
  gtk_widget_set_name(r180, "kp-rotate-180");
  gtk_check_button_set_group(GTK_CHECK_BUTTON(r180), GTK_CHECK_BUTTON(r90));
  GtkWidget *r270 = gtk_check_button_new_with_label(_("270 degrees"));
  gtk_widget_set_name(r270, "kp-rotate-270");
  gtk_check_button_set_group(GTK_CHECK_BUTTON(r270), GTK_CHECK_BUTTON(r90));
  GtkWidget *custom = gtk_check_button_new_with_label(_("Custom:"));
  gtk_widget_set_name(custom, "kp-rotate-custom");
  gtk_check_button_set_group(GTK_CHECK_BUTTON(custom), GTK_CHECK_BUTTON(r90));
  gtk_check_button_set_active(GTK_CHECK_BUTTON(custom), rotate_last_custom_angle != 90 &&
                              rotate_last_custom_angle != 180 && rotate_last_custom_angle != 270);

  GtkWidget *spin = gtk_spin_button_new_with_range(-359, 359, 1);
  gtk_widget_set_name(spin, "kp-rotate-angle");
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), rotate_last_custom_angle);
  gtk_widget_set_sensitive(spin, gtk_check_button_get_active(GTK_CHECK_BUTTON(custom)));
  g_signal_connect(custom, "toggled", G_CALLBACK(rotate_custom_toggled), spin);

  GtkWidget *custom_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(custom_row), custom);
  gtk_box_append(GTK_BOX(custom_row), spin);
  gtk_box_append(GTK_BOX(custom_row), gtk_label_new(_("degrees")));

  GtkWidget *apply = gtk_button_new_with_label(_("Rotate"));
  gtk_widget_set_name(apply, "kp-rotate-apply");
  gtk_widget_add_css_class(apply, "suggested-action");
  gtk_widget_set_halign(apply, GTK_ALIGN_END);
  g_object_set_data(G_OBJECT(apply), "kp-cw", cw);
  g_object_set_data(G_OBJECT(apply), "kp-90", r90);
  g_object_set_data(G_OBJECT(apply), "kp-180", r180);
  g_object_set_data(G_OBJECT(apply), "kp-270", r270);
  g_object_set_data(G_OBJECT(apply), "kp-angle", spin);
  g_signal_connect(apply, "clicked", G_CALLBACK(rotate_dialog_apply), self);

  gtk_box_append(GTK_BOX(box), cw);
  gtk_box_append(GTK_BOX(box), ccw);
  gtk_box_append(GTK_BOX(box), r90);
  gtk_box_append(GTK_BOX(box), r180);
  gtk_box_append(GTK_BOX(box), r270);
  gtk_box_append(GTK_BOX(box), custom_row);
  gtk_box_append(GTK_BOX(box), apply);
  adw_dialog_set_child(dialog, box);
  adw_dialog_present(dialog, GTK_WIDGET(self));
}

/* Skew (kpTransformSkewDialog): two angles, -89..89 degrees, negated
 * into kpPixmapFX's convention on the way to kp_image_skewed(). */
static void
skew_apply(GtkButton *button, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);

  GtkWidget *h_spin = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-h"));
  GtkWidget *v_spin = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-v"));
  int hangle = (int) gtk_spin_button_get_value(GTK_SPIN_BUTTON(h_spin));
  int vangle = (int) gtk_spin_button_get_value(GTK_SPIN_BUTTON(v_spin));

  GtkWidget *dialog = gtk_widget_get_ancestor(GTK_WIDGET(button), ADW_TYPE_DIALOG);
  if (dialog)
    adw_dialog_close(ADW_DIALOG(dialog));

  if (hangle == 0 && vangle == 0)
    return;

  KpImage *sel = NULL;
  KpRect r;
  gboolean was_floating;
  if (kp_canvas_has_selection(self->canvas) &&
      selection_pixmap(self, &sel, &r, &was_floating)) {
    KpImage *skewed = kp_image_skewed(sel, -hangle, -vangle);
    kp_image_free(sel);
    KpRect nr = centred_on_rect(r, kp_image_width(skewed), kp_image_height(skewed));
    apply_selection_transform(self, _("Skew Selection"), skewed, nr, was_floating, r);
    return;
  }

  apply_image_command(self,
                      kp_image_skewed(kp_document_image(self->doc), -hangle, -vangle),
                      _("Skew Image"));
}

static void
action_skew(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  AdwDialog *dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, kp_canvas_has_selection(self->canvas)
                                 ? _("Skew Selection") : _("Skew Image"));

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 18);
  gtk_widget_set_margin_end(box, 18);
  gtk_widget_set_margin_top(box, 18);
  gtk_widget_set_margin_bottom(box, 18);

  GtkWidget *h_spin = gtk_spin_button_new_with_range(-89, 89, 1);
  gtk_widget_set_name(h_spin, "kp-skew-h");
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(h_spin), 0);
  GtkWidget *v_spin = gtk_spin_button_new_with_range(-89, 89, 1);
  gtk_widget_set_name(v_spin, "kp-skew-v");
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(v_spin), 0);

  GtkWidget *h_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(h_row), gtk_label_new(_("Horizontal (degrees)")));
  gtk_box_append(GTK_BOX(h_row), h_spin);
  GtkWidget *v_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(v_row), gtk_label_new(_("Vertical (degrees)")));
  gtk_box_append(GTK_BOX(v_row), v_spin);

  GtkWidget *apply = gtk_button_new_with_label(_("Apply"));
  gtk_widget_set_name(apply, "kp-skew-apply");
  gtk_widget_add_css_class(apply, "suggested-action");
  gtk_widget_set_halign(apply, GTK_ALIGN_END);
  g_object_set_data(G_OBJECT(apply), "kp-h", h_spin);
  g_object_set_data(G_OBJECT(apply), "kp-v", v_spin);
  g_signal_connect(apply, "clicked", G_CALLBACK(skew_apply), self);

  gtk_box_append(GTK_BOX(box), h_row);
  gtk_box_append(GTK_BOX(box), v_row);
  gtk_box_append(GTK_BOX(box), apply);
  adw_dialog_set_child(dialog, box);
  adw_dialog_present(dialog, GTK_WIDGET(self));
}

/* KolourPaint's Resize / Scale dialog (kpTransformResizeScaleDialog):
 * Resize changes the canvas size and leaves the pixels alone - new area
 * on the right and bottom, or the picture cut at the right and bottom -
 * while Scale stretches the pixels themselves (nearest-neighbour, hard
 * edges back) and Smooth Scale blends them. The old dialog here only
 * ever scaled while calling itself Resize, and it closed the dialog
 * before reading the spins back, which could read values out of widgets
 * the close had already torn down. */
static void
resize_keep_aspect(GtkSpinButton *spin, gpointer user_data)
{
  (void) user_data;
  GtkWidget *keep = GTK_WIDGET(g_object_get_data(G_OBJECT(spin), "kp-keep"));
  GtkWidget *other = GTK_WIDGET(g_object_get_data(G_OBJECT(spin), "kp-other"));
  if (!keep || !other || !gtk_check_button_get_active(GTK_CHECK_BUTTON(keep)))
    return;

  int orig_w = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(keep), "kp-orig-w"));
  int orig_h = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(keep), "kp-orig-h"));
  if (orig_w < 1 || orig_h < 1)
    return;

  double value = gtk_spin_button_get_value(spin);
  double fitted = g_object_get_data(G_OBJECT(spin), "kp-is-width")
                    ? value * (double) orig_h / (double) orig_w
                    : value * (double) orig_w / (double) orig_h;

  g_signal_handlers_block_by_func(other, G_CALLBACK(resize_keep_aspect), user_data);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(other), CLAMP(lround(fitted), 1.0, 8192.0));
  g_signal_handlers_unblock_by_func(other, G_CALLBACK(resize_keep_aspect), user_data);
}

static void
resize_apply(GtkButton *button, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);

  GtkWidget *width  = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-width"));
  GtkWidget *height = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-height"));
  GtkWidget *op_resize = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-op-resize"));
  GtkWidget *op_smooth = GTK_WIDGET(g_object_get_data(G_OBJECT(button), "kp-op-smooth"));

  /* Read everything before closing: closing can dispose the dialog and
   * the spins with it. */
  int w = (int) gtk_spin_button_get_value(GTK_SPIN_BUTTON(width));
  int h = (int) gtk_spin_button_get_value(GTK_SPIN_BUTTON(height));
  gboolean do_resize = gtk_check_button_get_active(GTK_CHECK_BUTTON(op_resize));
  gboolean smooth = gtk_check_button_get_active(GTK_CHECK_BUTTON(op_smooth));

  GtkWidget *dialog = gtk_widget_get_ancestor(GTK_WIDGET(button), ADW_TYPE_DIALOG);
  if (dialog)
    adw_dialog_close(ADW_DIALOG(dialog));

  KpImage *img = kp_document_image(self->doc);
  if (w == kp_image_width(img) && h == kp_image_height(img))
    return;

  if (do_resize)
    apply_image_command(self, kp_image_extended(img, w, h), _("Resize Image"));
  else if (smooth)
    apply_image_command(self, kp_image_scaled(img, w, h, TRUE), _("Smooth Scale Image"));
  else
    apply_image_command(self, kp_image_scaled(img, w, h, FALSE), _("Scale Image"));
}

static void
action_resize(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  AdwDialog *dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, _("Resize / Scale"));

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 18);
  gtk_widget_set_margin_end(box, 18);
  gtk_widget_set_margin_top(box, 18);
  gtk_widget_set_margin_bottom(box, 18);

  KpImage *img = kp_document_image(self->doc);

  /* Operation: Resize keeps the pixels and changes the canvas, the two
   * scales stretch the pixels to the new size. */
  GtkWidget *op_resize = gtk_check_button_new_with_label(_("Resize"));
  gtk_widget_set_name(op_resize, "kp-resize-op-resize");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(op_resize), TRUE);
  GtkWidget *op_scale = gtk_check_button_new_with_label(_("Scale"));
  gtk_widget_set_name(op_scale, "kp-resize-op-scale");
  gtk_check_button_set_group(GTK_CHECK_BUTTON(op_scale), GTK_CHECK_BUTTON(op_resize));
  GtkWidget *op_smooth = gtk_check_button_new_with_label(_("Smooth Scale"));
  gtk_widget_set_name(op_smooth, "kp-resize-op-smooth");
  gtk_check_button_set_group(GTK_CHECK_BUTTON(op_smooth), GTK_CHECK_BUTTON(op_resize));

  GtkWidget *width = gtk_spin_button_new_with_range(1, 8192, 1);
  gtk_widget_set_name(width, "kp-resize-width");
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(width), kp_image_width(img));
  GtkWidget *height = gtk_spin_button_new_with_range(1, 8192, 1);
  gtk_widget_set_name(height, "kp-resize-height");
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(height), kp_image_height(img));

  GtkWidget *keep = gtk_check_button_new_with_label(_("Keep aspect ratio"));
  gtk_widget_set_name(keep, "kp-resize-keep-aspect");
  g_object_set_data(G_OBJECT(keep), "kp-orig-w",
                    GINT_TO_POINTER(kp_image_width(img)));
  g_object_set_data(G_OBJECT(keep), "kp-orig-h",
                    GINT_TO_POINTER(kp_image_height(img)));
  g_object_set_data(G_OBJECT(width), "kp-other", height);
  g_object_set_data(G_OBJECT(width), "kp-keep", keep);
  g_object_set_data(G_OBJECT(width), "kp-is-width", GINT_TO_POINTER(1));
  g_object_set_data(G_OBJECT(height), "kp-other", width);
  g_object_set_data(G_OBJECT(height), "kp-keep", keep);
  g_signal_connect(width, "value-changed", G_CALLBACK(resize_keep_aspect), self);
  g_signal_connect(height, "value-changed", G_CALLBACK(resize_keep_aspect), self);

  GtkWidget *w_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(w_row), gtk_label_new(_("Width")));
  gtk_box_append(GTK_BOX(w_row), width);

  GtkWidget *h_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(h_row), gtk_label_new(_("Height")));
  gtk_box_append(GTK_BOX(h_row), height);

  GtkWidget *apply = gtk_button_new_with_label(_("Resize"));
  gtk_widget_set_name(apply, "kp-resize-apply");
  gtk_widget_add_css_class(apply, "suggested-action");
  gtk_widget_set_halign(apply, GTK_ALIGN_END);

  g_object_set_data(G_OBJECT(apply), "kp-width", width);
  g_object_set_data(G_OBJECT(apply), "kp-height", height);
  g_object_set_data(G_OBJECT(apply), "kp-op-resize", op_resize);
  g_object_set_data(G_OBJECT(apply), "kp-op-smooth", op_smooth);
  g_signal_connect(apply, "clicked", G_CALLBACK(resize_apply), self);

  gtk_box_append(GTK_BOX(box), op_resize);
  gtk_box_append(GTK_BOX(box), op_scale);
  gtk_box_append(GTK_BOX(box), op_smooth);
  gtk_box_append(GTK_BOX(box), w_row);
  gtk_box_append(GTK_BOX(box), h_row);
  gtk_box_append(GTK_BOX(box), keep);
  gtk_box_append(GTK_BOX(box), apply);
  adw_dialog_set_child(dialog, box);

  adw_dialog_present(dialog, GTK_WIDGET(self));
}

/* ------------------------------------------------------------------ effects
 *
 * KolourPaint's Colors/Image menu acts on the selection when there is one and
 * on the whole image when there is not, and each entry is one undo step. Same
 * rule here: the effect runs over a rectangle and the rectangle's pixels go
 * into a region command. */

typedef void (*KpEffectFn) (KpImage *, KpRect);

static void
apply_effect(KpWindow *self, const char *name, KpEffectFn fn)
{
  /* A floating selection gets the effect on its own pixmap, in place -
   * settling it first and effecting the rectangle would hit the base
   * pixels showing through its transparent corners, which are not part
   * of the selection. Like a resize-handle drag, that records nothing
   * until the pixmap lands. */
  if (kp_canvas_has_selection(self->canvas) && kp_canvas_has_floating(self->canvas)) {
    KpImage *floating = kp_canvas_peek_floating(self->canvas);
    fn(floating, (KpRect){ 0, 0, kp_image_width(floating), kp_image_height(floating) });
    kp_document_set_modified(self->doc, TRUE);
    gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
    update_status(self);
    update_title(self);
    return;
  }

  settle(self, NULL);

  KpRect r = kp_canvas_has_selection(self->canvas) ? clipped_selection(self)
                                                   : image_rect(self);
  if (!kp_rect_valid(r))
    return;

  KpImage *img = kp_document_image(self->doc);

  guint32 *before = kp_image_region_get(img, r);
  fn(img, r);
  guint32 *after = kp_image_region_get(img, r);

  push_history(self, kp_command_region_new(name, r, before, after));
  g_free(before);
  g_free(after);

  gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  update_status(self);
  update_title(self);
}

static void fx_invert(KpImage *i, KpRect r)      { kp_effect_invert(i, r); }
static void fx_grayscale(KpImage *i, KpRect r)   { kp_effect_grayscale(i, r); }
static void fx_black_white(KpImage *i, KpRect r) { kp_effect_black_white(i, r); }
static void fx_blur(KpImage *i, KpRect r)        { kp_effect_blur(i, r, 3); }

static void
action_invert(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  apply_effect(KP_WINDOW(user_data), _("Invert Colors"), fx_invert);
}

static void
action_grayscale(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  apply_effect(KP_WINDOW(user_data), _("Reduce To Grayscale"), fx_grayscale);
}

static void
action_black_white(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  apply_effect(KP_WINDOW(user_data), _("Convert To Black And White"), fx_black_white);
}

/* KolourPaint's "Blur" is literally a confidentiality blur - the menu item
 * says "Make Confidential". */
static void
action_blur(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  (void) action; (void) param;
  apply_effect(KP_WINDOW(user_data), _("Blur"), fx_blur);
}

/* Clear paints the background colour, not transparency: in KolourPaint the
 * background is the second palette colour and a cleared canvas is still a
 * canvas. */
static void
action_clear(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  KpRect r = kp_canvas_has_selection(self->canvas) ? clipped_selection(self)
                                                   : image_rect(self);
  if (!kp_rect_valid(r))
    return;

  KpImage *img = kp_document_image(self->doc);
  KpColor bg = kp_canvas_get_context(self->canvas)->secondary;

  guint32 *before = kp_image_region_get(img, r);
  kp_image_fill_rect(img, r, bg);
  guint32 *after = kp_image_region_get(img, r);

  push_history(self, kp_command_region_new(_("Clear"), r, before, after));
  g_free(before);
  g_free(after);

  gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  update_status(self);
  update_title(self);
}

static void
action_auto_crop(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  KpImage *img = kp_document_image(self->doc);
  KpColor bg = kp_canvas_get_context(self->canvas)->secondary;

  KpRect r = kp_image_autocrop_rect(img, bg);
  if (!kp_rect_valid(r))
    return;
  if (r.x == 0 && r.y == 0 && r.w == kp_image_width(img) && r.h == kp_image_height(img))
    return;                       /* nothing to do, and nothing to undo */

  apply_image_command(self, kp_image_extract(img, r), _("Auto Crop"));
}

/* ------------------------------------------------- the More Effects dialog
 *
 * One dialog for the effects that need parameters, previewing straight onto
 * the canvas the way kpEffectsDialog does: the pixels are restored and the
 * effect re-applied on every slider move, and only an Apply turns it into a
 * command. */

typedef struct {
  KpWindow      *win;
  KpRect         rect;
  guint32       *before;          /* what the canvas looked like on open */
  gboolean       applied;
  gboolean       closed;          /* no previews after the dialog went away */
  GtkWidget     *dropdown;
  GtkWidget     *stack;
  GtkAdjustment *flatten;
  GtkAdjustment *soften;
  GtkAdjustment *hue, *sat, *val;
} EffectUi;

static const char *const kEffectNames[] = {
  "Balance", "Emboss", "Flatten", "Histogram Equalizer",
  "Hue, Saturation, Value", "Invert", "Soften & Sharpen",
};

static GtkWidget *
scale_row(const char *label, double min, double max, double value, GtkAdjustment **out)
{
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *name = gtk_label_new(label);
  gtk_widget_set_halign(name, GTK_ALIGN_START);
  gtk_widget_set_hexpand(name, TRUE);

  GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, 1);
  gtk_range_set_value(GTK_RANGE(scale), value);
  gtk_widget_set_hexpand(scale, TRUE);
  gtk_scale_set_draw_value(GTK_SCALE(scale), TRUE);

  if (out)
    *out = gtk_range_get_adjustment(GTK_RANGE(scale));

  gtk_box_append(GTK_BOX(row), name);
  gtk_box_append(GTK_BOX(row), scale);
  return row;
}

static void
effects_preview(EffectUi *ui)
{
  /* Tearing the dialog down resets its adjustments, which fires value-changed
   * one last time; a preview after the close would repaint over the restore. */
  if (ui->closed || !ui->before)
    return;

  KpImage *img = kp_document_image(ui->win->doc);

  /* always start from the untouched pixels, never from last frame's result */
  kp_image_region_put(img, ui->rect, ui->before);

  switch ((int) gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->dropdown))) {
    case 0: kp_effect_balance(img, ui->rect); break;
    case 1: kp_effect_emboss(img, ui->rect); break;
    case 2: kp_effect_flatten(img, ui->rect, (int) gtk_adjustment_get_value(ui->flatten)); break;
    case 3: kp_effect_tone_enhance(img, ui->rect); break;
    case 4: kp_effect_hsv(img, ui->rect,
                          (int) gtk_adjustment_get_value(ui->hue),
                          (int) gtk_adjustment_get_value(ui->sat),
                          (int) gtk_adjustment_get_value(ui->val)); break;
    case 5: kp_effect_invert(img, ui->rect); break;
    case 6: {
      int amount = (int) gtk_adjustment_get_value(ui->soften);
      if (amount < 0)
        kp_effect_blur(img, ui->rect, MAX(1, -amount / 25));
      else if (amount > 0)
        kp_effect_sharpen(img, ui->rect, amount);
      break;
    }
  }

  gtk_widget_queue_draw(GTK_WIDGET(ui->win->canvas));
}

static void
effects_value_changed(GtkAdjustment *adj, gpointer user_data)
{
  (void) adj;
  effects_preview((EffectUi *) user_data);
}

static void
effects_choice_changed(GObject *obj, GParamSpec *pspec, gpointer user_data)
{
  EffectUi *ui = user_data;
  (void) obj; (void) pspec;

  static const char *const pages[] = { "none", "none", "flatten", "none", "hsv", "none", "soften" };
  gtk_stack_set_visible_child_name(GTK_STACK(ui->stack),
                                   pages[gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->dropdown))]);
  effects_preview(ui);
}

static void
effects_apply(GtkButton *button, gpointer user_data)
{
  EffectUi *ui = user_data;
  (void) button;

  KpImage *img = kp_document_image(ui->win->doc);
  guint32 *after = kp_image_region_get(img, ui->rect);

  int which = (int) gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->dropdown));
  ui->win->last_effect = which;

  push_history(ui->win,
                  kp_command_region_new(_(kEffectNames[which]), ui->rect, ui->before, after));
  g_free(after);

  ui->applied = TRUE;
  g_clear_pointer(&ui->before, g_free);

  update_status(ui->win);
  update_title(ui->win);

  GtkWidget *dialog = gtk_widget_get_ancestor(GTK_WIDGET(button), ADW_TYPE_DIALOG);
  if (dialog)
    adw_dialog_close(ADW_DIALOG(dialog));
}

static void
effects_closed(AdwDialog *dialog, gpointer user_data)
{
  EffectUi *ui = user_data;

  ui->closed = TRUE;

  if (ui->win->effects_dialog == dialog)
    ui->win->effects_dialog = NULL;

  if (ui->applied)
    return;

  /* Cancel, Escape, or the window closing: the canvas goes back to how it was */
  kp_image_region_put(kp_document_image(ui->win->doc), ui->rect, ui->before);
  gtk_widget_queue_draw(GTK_WIDGET(ui->win->canvas));
}

static void
effect_ui_free(gpointer data)
{
  EffectUi *ui = data;
  g_clear_pointer(&ui->before, g_free);
  g_free(ui);
}

static void
action_more_effects(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action; (void) param;

  KpRect r = kp_canvas_has_selection(self->canvas) ? clipped_selection(self)
                                                   : image_rect(self);
  if (!kp_rect_valid(r))
    return;

  EffectUi *ui = g_new0(EffectUi, 1);
  ui->win = self;
  ui->rect = r;
  ui->before = kp_image_region_get(kp_document_image(self->doc), r);

  AdwDialog *dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, kp_canvas_has_selection(self->canvas)
                                 ? _("More Image Effects (Selection)")
                                 : _("More Image Effects"));
  adw_dialog_set_content_width(dialog, 460);

  GtkWidget *view = adw_toolbar_view_new();

  GtkWidget *header = adw_header_bar_new();
  GtkWidget *cancel = gtk_button_new_with_label(_("Cancel"));
  g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(adw_dialog_close), dialog);
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);

  GtkWidget *apply = gtk_button_new_with_label(_("Apply"));
  gtk_widget_add_css_class(apply, "suggested-action");
  g_signal_connect(apply, "clicked", G_CALLBACK(effects_apply), ui);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), apply);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 18);
  gtk_widget_set_margin_end(box, 18);
  gtk_widget_set_margin_top(box, 18);
  gtk_widget_set_margin_bottom(box, 18);

  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_box_append(GTK_BOX(row), gtk_label_new(_("Effect")));

  const char *strings[] = { N_("Balance"), N_("Emboss"), N_("Flatten"),
                            N_("Histogram Equalizer"), N_("Hue, Saturation, Value"),
                            N_("Invert"), N_("Soften & Sharpen"), NULL };
  ui->dropdown = gtk_drop_down_new_from_strings(strings);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->dropdown), self->last_effect);
  gtk_widget_set_hexpand(ui->dropdown, TRUE);
  gtk_box_append(GTK_BOX(row), ui->dropdown);
  gtk_box_append(GTK_BOX(box), row);

  ui->stack = gtk_stack_new();

  GtkWidget *none = gtk_label_new(_("This effect has no settings."));
  gtk_widget_set_margin_top(none, 6);
  gtk_stack_add_named(GTK_STACK(ui->stack), none, "none");

  ui->flatten = NULL;
  GtkWidget *flatten_row = scale_row(_("Levels"), 2, 256, 8, &ui->flatten);
  gtk_stack_add_named(GTK_STACK(ui->stack), flatten_row, "flatten");

  GtkWidget *hsv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_box_append(GTK_BOX(hsv), scale_row(_("Hue"), -180, 180, 0, &ui->hue));
  gtk_box_append(GTK_BOX(hsv), scale_row(_("Saturation"), -100, 100, 0, &ui->sat));
  gtk_box_append(GTK_BOX(hsv), scale_row(_("Value"), -100, 100, 0, &ui->val));
  gtk_stack_add_named(GTK_STACK(ui->stack), hsv, "hsv");

  GtkWidget *soften_row = scale_row(_("Soften (-) / Sharpen (+)"), -100, 100, 0, &ui->soften);
  gtk_stack_add_named(GTK_STACK(ui->stack), soften_row, "soften");

  gtk_box_append(GTK_BOX(box), ui->stack);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), box);
  adw_dialog_set_child(dialog, view);

  g_object_set_data_full(G_OBJECT(dialog), "kp-effect-ui", ui, effect_ui_free);
  g_signal_connect(dialog, "closed", G_CALLBACK(effects_closed), ui);
  g_signal_connect(ui->dropdown, "notify::selected", G_CALLBACK(effects_choice_changed), ui);

  GtkAdjustment *adjs[] = { ui->flatten, ui->soften, ui->hue, ui->sat, ui->val };
  for (guint i = 0; i < G_N_ELEMENTS(adjs); i++)
    g_signal_connect(adjs[i], "value-changed", G_CALLBACK(effects_value_changed), ui);

  self->effects_dialog = dialog;
  effects_choice_changed(G_OBJECT(ui->dropdown), NULL, ui);

  adw_dialog_present(dialog, GTK_WIDGET(self));
}

static void
action_zoom(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) param;
  const char *name = g_action_get_name(G_ACTION(action));

  if (g_strcmp0(name, "zoom-in") == 0)
    kp_canvas_zoom_step(self->canvas, +1);
  else if (g_strcmp0(name, "zoom-out") == 0)
    kp_canvas_zoom_step(self->canvas, -1);
  else if (g_strcmp0(name, "zoom-actual") == 0)
    kp_canvas_set_zoom_percent(self->canvas, 100);
  else {
    kp_canvas_fit(self->canvas, gtk_widget_get_width(self->scrolled),
                  gtk_widget_get_height(self->scrolled));

    /* A fit shows the whole image; whatever was scrolled off before should be
     * back in view. */
    gtk_adjustment_set_value(gtk_scrolled_window_get_hadjustment(
                               GTK_SCROLLED_WINDOW(self->scrolled)), 0);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(
                               GTK_SCROLLED_WINDOW(self->scrolled)), 0);
  }

  update_status(self);
}

/* A level picked from the zoom menu. */
static void
action_zoom_to(GSimpleAction *action, GVariant *param, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) action;

  kp_canvas_set_zoom_percent(self->canvas, (int) g_variant_get_int64(param));
  update_status(self);
}

/* KolourPaint's Zoom menu: the ladder, plus the two fits. */
static GMenuModel *
zoom_menu_model(void)
{
  GMenu *menu = g_menu_new();

  int n = 0;
  const int *ladder = kp_canvas_zoom_ladder(&n);
  for (int i = 0; i < n && ladder[i] <= 1600; i++) {
    char *label = g_strdup_printf("%d%%", ladder[i]);
    GMenuItem *item = g_menu_item_new(label, "win.zoom-to");
    g_menu_item_set_action_and_target_value(item, "win.zoom-to",
                                            g_variant_new_int64(ladder[i]));
    g_menu_append_item(menu, item);
    g_object_unref(item);
    g_free(label);
  }

  GMenu *fits = g_menu_new();
  g_menu_append(fits, _("Actual Size"), "win.zoom-actual");
  g_menu_append(fits, _("Fit to Window"), "win.zoom-fit");
  g_menu_freeze(fits);
  g_menu_append_section(menu, NULL, G_MENU_MODEL(fits));
  g_object_unref(fits);

  g_menu_freeze(menu);
  return G_MENU_MODEL(menu);
}

/* ------------------------------------------------------------- options */

/* GtkSpinButton is not a GtkRange in GTK4 (it was in GTK3): asking for
 * gtk_range_get_value() here trips GTK_IS_RANGE and hands back 0, which then
 * clamps to a 1px brush. */
static void
on_brush_width_changed(GtkSpinButton *spin, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  kp_canvas_get_context(self->canvas)->brush_width =
      MAX(1, (int) gtk_spin_button_get_value(spin));
}

static void
on_similarity_changed(GtkRange *range, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  kp_canvas_get_context(self->canvas)->similarity = (int) gtk_range_get_value(range);
}

static void
on_fill_toggled(GtkCheckButton *check, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  kp_canvas_get_context(self->canvas)->fill_shapes = gtk_check_button_get_active(check);
}

/* Pango's family list with the generic families first - a dropdown that starts
 * with "Cantarell" hides the three names that actually mean something to a
 * paint program. Built once; the dropdown copies the strings. */
static const char *const *
font_families(void)
{
  static char **families;
  if (families)
    return (const char *const *) families;

  GPtrArray *out = g_ptr_array_new();
  const char *generics[] = { "Sans", "Serif", "Monospace" };
  for (guint g = 0; g < G_N_ELEMENTS(generics); g++)
    g_ptr_array_add(out, g_strdup(generics[g]));

  PangoFontMap *map = pango_cairo_font_map_get_default();
  PangoFontFamily **list = NULL;
  int n = 0;
  pango_font_map_list_families(map, &list, &n);

  for (int i = 0; i < n; i++) {
    const char *name = pango_font_family_get_name(list[i]);
    gboolean dup = FALSE;
    for (guint j = 0; j < out->len && !dup; j++)
      dup = g_strcmp0(g_ptr_array_index(out, j), name) == 0;
    if (!dup)
      g_ptr_array_add(out, g_strdup(name));
  }
  g_free(list);

  g_ptr_array_add(out, NULL);
  families = (char **) g_ptr_array_free(out, FALSE);
  return (const char *const *) families;
}

static void
apply_font(KpWindow *self)
{
  KpToolContext *ctx = kp_canvas_get_context(self->canvas);

  const char *family = ctx->text_family ? ctx->text_family : "Sans";
  GObject *item = gtk_drop_down_get_selected_item(GTK_DROP_DOWN(self->font_family));
  if (GTK_IS_STRING_OBJECT(item))
    family = gtk_string_object_get_string(GTK_STRING_OBJECT(item));

  double size = gtk_spin_button_get_value(GTK_SPIN_BUTTON(self->font_size));

  g_free(ctx->text_family);
  ctx->text_family = g_strdup(family);
  ctx->text_size = size;

  /* Restyle the box that is open, the way kpToolTextChangeStyleCommand does -
   * the font changes the text you have already typed, not just the next char. */
  if (ctx->text) {
    kp_text_box_set_font(ctx->text, family, size);
    gtk_widget_queue_draw(GTK_WIDGET(self->canvas));
  }
}

static void
on_font_family_changed(GObject *obj, GParamSpec *pspec, gpointer user_data)
{
  (void) obj; (void) pspec;
  apply_font(KP_WINDOW(user_data));
}

static void
on_font_size_changed(GtkSpinButton *spin, gpointer user_data)
{
  (void) spin;
  apply_font(KP_WINDOW(user_data));
}

static void
on_primary_color_changed(GObject *button, GParamSpec *pspec, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) pspec;
  if (!KP_IS_CANVAS(self->canvas))   /* the notify can arrive during teardown */
    return;
  const GdkRGBA *rgba = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(button));
  if (rgba)
    kp_canvas_get_context(self->canvas)->primary = rgba_to_color(rgba);
}

/* The picker writes the context directly, bypassing the buttons - so the
 * buttons are told here, or they keep showing the previous color while
 * every tool paints with the picked one. Setting a button re-enters
 * on_primary/secondary_color_changed with the same color, which is
 * harmless. Both are synced: the signal carries no button, and the
 * unchanged one simply rewrites itself. */
static void
on_color_picked(KpCanvas *canvas, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) canvas;
  if (!self->primary_button || !self->secondary_button)
    return;

  KpToolContext *ctx = kp_canvas_get_context(self->canvas);
  GdkRGBA primary = color_to_rgba(ctx->primary);
  GdkRGBA secondary = color_to_rgba(ctx->secondary);
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(self->primary_button), &primary);
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(self->secondary_button), &secondary);
}

static void
on_secondary_color_changed(GObject *button, GParamSpec *pspec, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);
  (void) pspec;
  if (!KP_IS_CANVAS(self->canvas))
    return;
  const GdkRGBA *rgba = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(button));
  if (rgba)
    kp_canvas_get_context(self->canvas)->secondary = rgba_to_color(rgba);
}

/* Tool selection is a single stateful action whose state is the tool id. A
 * GtkToggleButton bound to it is active exactly when its target equals the
 * state, which gives KolourPaint's exclusive palette for free - the old
 * hand-rolled "toggled" handler only ever turned buttons *on*, so every tool
 * you clicked stayed pressed alongside the others. */
static void
action_tool(GSimpleAction *action, GVariant *parameter, gpointer user_data)
{
  KpWindow *self = KP_WINDOW(user_data);

  KpTool *tool = kp_tool_find(g_variant_get_string(parameter, NULL));
  if (!tool)
    return;

  self->tool = tool;
  kp_canvas_set_tool(self->canvas, tool);   /* commits an open text box */
  g_simple_action_set_state(action, parameter);

  /* Leaving the Selection tool destroys the selection, which is what
   * KolourPaint does as well: kpToolToolBar::slotToolButtonClicked() calls the
   * outgoing tool's endInternal(), kpAbstractSelectionTool::end() finds a
   * selection and calls pushOntoDocument(), and that is
   * kpToolSelectionEnvironment::deselectSelection() -> slotDeselect(). A border
   * outliving the only tool that can move, resize or drop it is decoration you
   * cannot get rid of.
   *
   * KolourPaint's trigger is leaving the selection tool; ours is arriving at
   * any other one. The two agree everywhere reachable, because every way of
   * making a selection here (Ctrl+A, a paste) lands in the selection tool
   * first, so no other tool ever has one to keep. */
  if (strcmp(tool->id, "select") != 0)
    kp_canvas_set_selection(self->canvas, kp_rect_empty());

  if (self->text_options)
    gtk_widget_set_visible(self->text_options, strcmp(tool->id, "text") == 0);

  update_status(self);
}

/* ------------------------------------------------------- color palette */

/* KolourPaint's default palette is KDE's 40-colour set (colors/40.colors):
 * eight greys, then one group per hue from darkest to lightest. Laid out the
 * same way here - a column per hue group - so the grid reads like the
 * original rather than as a rainbow strip. */
typedef struct { const char *name; guint8 r, g, b; } KpPaletteColor;

static const KpPaletteColor kp_palette[] = {
  /* greys */
  { "Black", 0, 0, 0 }, { "Almost black", 48, 48, 48 },
  { "Very dark gray", 88, 88, 88 }, { "Dark gray", 128, 128, 128 },
  { "Mid gray", 160, 160, 160 }, { "Light gray", 195, 195, 195 },
  { "Very light gray", 220, 220, 220 }, { "White", 255, 255, 255 },
  /* reds */
  { "Very dark red", 64, 0, 0 }, { "Dark red", 128, 0, 0 },
  { "Mid red", 192, 0, 0 }, { "Red", 255, 0, 0 },
  { "Light red", 255, 192, 192 },
  /* greens */
  { "Very dark green", 0, 64, 0 }, { "Dark green", 0, 128, 0 },
  { "Mid green", 0, 192, 0 }, { "Green", 0, 255, 0 },
  { "Light green", 192, 255, 192 },
  /* blues */
  { "Dark blue", 0, 0, 128 }, { "Mid blue", 0, 0, 192 },
  { "Blue", 0, 0, 255 }, { "Light blue", 192, 192, 255 },
  /* yellows */
  { "Very dark yellow", 64, 64, 0 }, { "Dark yellow", 128, 128, 0 },
  { "Mid yellow", 192, 192, 0 }, { "Yellow", 255, 255, 0 },
  { "Light yellow", 255, 255, 192 },
  /* cyans */
  { "Very dark cyan", 0, 64, 64 }, { "Dark cyan", 0, 128, 128 },
  { "Mid cyan", 0, 192, 192 }, { "Cyan", 0, 255, 255 },
  { "Light cyan", 192, 255, 255 },
  /* magentas */
  { "Dark magenta", 128, 0, 128 }, { "Mid magenta", 192, 0, 192 },
  { "Magenta", 255, 0, 255 }, { "Light magenta", 255, 192, 255 },
  /* oranges */
  { "Dark orange", 192, 88, 0 }, { "Orange", 255, 128, 0 },
  { "Light orange", 255, 168, 88 }, { "Very light orange", 255, 220, 168 },
};

#define KP_PALETTE_COLUMNS 8   /* greys, red, green, blue, yellow, cyan, magenta, orange */
#define KP_PALETTE_ROWS    8   /* the grey column is the tallest */
#define KP_PALETTE_TOOL_COLUMNS 2  /* KolourPaint's tool palette is two wide */

/* Column boundaries in kp_palette[]: where each hue group starts. */
static const guint8 kp_palette_column_start[KP_PALETTE_COLUMNS + 1] = {
  0, 8, 13, 18, 22, 27, 32, 36, 40
};

typedef struct { KpWindow *win; KpColor color; } KpCell;

static void
cell_draw(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data)
{
  (void) area;
  KpCell *cell = data;
  GdkRGBA rgba = color_to_rgba(cell->color);

  gdk_cairo_set_source_rgba(cr, &rgba);
  cairo_rectangle(cr, 0, 0, w, h);
  cairo_fill(cr);

  /* white and near-white cells would otherwise vanish into the chrome */
  cairo_set_line_width(cr, 1.0);
  cairo_set_source_rgba(cr, 0, 0, 0, 0.4);
  cairo_rectangle(cr, 0.5, 0.5, w - 1, h - 1);
  cairo_stroke(cr);
}

static void
cell_left_clicked(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
  (void) g; (void) n; (void) x; (void) y;
  KpCell *cell = data;
  GdkRGBA rgba = color_to_rgba(cell->color);
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(cell->win->primary_button), &rgba);
}

static void
cell_right_clicked(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
  (void) g; (void) n; (void) x; (void) y;
  KpCell *cell = data;
  GdkRGBA rgba = color_to_rgba(cell->color);
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(cell->win->secondary_button), &rgba);
}

static GtkWidget *
color_cell(KpWindow *self, KpColor c, const char *name)
{
  KpCell *cell = g_new0(KpCell, 1);
  cell->win = self;
  cell->color = c;

  GtkWidget *b = gtk_button_new();
  gtk_widget_add_css_class(b, "kpaint-cell");
  char *tip = g_strdup_printf(_("%s\nclick: primary color, right click: secondary color"), name);
  gtk_widget_set_tooltip_text(b, tip);
  g_free(tip);

  GtkWidget *area = gtk_drawing_area_new();
  gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(area), 20);
  gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(area), 18);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), cell_draw, cell, g_free);
  gtk_button_set_child(GTK_BUTTON(b), area);

  GtkGesture *left = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(left), GDK_BUTTON_PRIMARY);
  g_signal_connect(left, "pressed", G_CALLBACK(cell_left_clicked), cell);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(left));

  GtkGesture *right = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), GDK_BUTTON_SECONDARY);
  g_signal_connect(right, "pressed", G_CALLBACK(cell_right_clicked), cell);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(right));

  return b;
}

/* The tool glyphs are ours (data/icons): Adwaita has no drawing-tool icons.
 * Two search paths so the app works both installed and straight out of the
 * build tree. */
static void
ensure_tool_icons(void)
{
  GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
#ifdef KP_ICON_DIR_BUILD
  gtk_icon_theme_add_search_path(theme, KP_ICON_DIR_BUILD);
#endif
#ifdef KP_ICON_DIR_INSTALL
  gtk_icon_theme_add_search_path(theme, KP_ICON_DIR_INSTALL);
#endif
}

static void
install_css(void)
{
  static const char *css =
    "box.kpaint-sidebar { padding: 8px; min-width: 200px;\n"
    "                     border-right: 1px solid alpha(currentColor, 0.15); }\n"
    "button.kpaint-cell { padding: 0; min-width: 20px; min-height: 18px; }\n"
    "button.kpaint-cell:hover { outline: 2px solid alpha(currentColor, 0.6); outline-offset: -2px; }\n"
    "/* the export dialog's preview backdrop: alpha shows as a checker */\n"
    ".kpaint-checker { background-image: repeating-linear-gradient(0deg, alpha(currentColor,0.18), alpha(currentColor,0.18) 8px, transparent 8px, transparent 16px), repeating-linear-gradient(90deg, alpha(currentColor,0.18), alpha(currentColor,0.18) 8px, transparent 8px, transparent 16px); }\n";

  static gboolean done = FALSE;
  if (done)
    return;
  done = TRUE;

  GtkCssProvider *provider = gtk_css_provider_new();
  gtk_css_provider_load_from_string(provider, css);
  gtk_style_context_add_provider_for_display(gdk_display_get_default(),
                                             GTK_STYLE_PROVIDER(provider),
                                             GTK_STYLE_PROVIDER_PRIORITY_THEME);
  g_object_unref(provider);
}

/* ------------------------------------------------------------- building */

static GtkWidget *
icon_button(const char *icon, const char *tip, const char *action)
{
  GtkWidget *b = gtk_button_new_from_icon_name(icon);
  gtk_widget_set_tooltip_text(b, tip);
  if (action)
    gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
  return b;
}

/* KolourPaint keeps Edit and Image as real menus; a single popover holds the
 * same commands here. */
static GMenuModel *
build_menu(void)
{
  GMenu *menu = g_menu_new();

  GMenu *edit = g_menu_new();
  g_menu_append(edit, _("Select All"),     "win.select-all");
  g_menu_append(edit, _("Deselect"),       "win.deselect");
  g_menu_append(edit, _("Cut"),            "win.cut");
  g_menu_append(edit, _("Copy"),           "win.copy");
  g_menu_append(edit, _("Paste"),          "win.paste");
  g_menu_append(edit, _("Delete Selection"), "win.delete-selection");
  g_menu_append_submenu(menu, _("Edit"), G_MENU_MODEL(edit));

  GMenu *image = g_menu_new();
  g_menu_append(image, _("Crop To Selection"), "win.crop");
  g_menu_append(image, _("Auto Crop"), "win.auto-crop");
  g_menu_append(image, _("Flip Horizontally"), "win.flip::h");
  g_menu_append(image, _("Flip Vertically"),   "win.flip::v");
  g_menu_append(image, _("Rotate 90°"),        "win.rotate-90");
  g_menu_append(image, _("Rotate 180°"),       "win.rotate-180");
  g_menu_append(image, _("Rotate 270°"),       "win.rotate-270");
  g_menu_append(image, _("Rotate…"),           "win.rotate-dialog");
  g_menu_append(image, _("Skew…"),             "win.skew");
  g_menu_append(image, _("Resize / Scale…"),     "win.resize");
  g_menu_append_submenu(menu, _("Image"), G_MENU_MODEL(image));

  GMenu *colors = g_menu_new();
  g_menu_append(colors, _("Invert Colors"),          "win.invert");
  g_menu_append(colors, _("Reduce To Grayscale"),    "win.grayscale");
  g_menu_append(colors, _("Convert To Black And White"), "win.black-white");
  g_menu_append(colors, _("Blur"),                   "win.blur");
  g_menu_append(colors, _("Clear"),                  "win.clear");
  g_menu_append(colors, _("More Effects…"),         "win.more-effects");
  g_menu_append_submenu(menu, _("Colors"), G_MENU_MODEL(colors));

  return G_MENU_MODEL(menu);
}

static void
kp_window_init(KpWindow *self)
{
  /* Matches the app id, so the window groups with the launcher in the shell's
   * alt-tab / dash and picks up the app-grid icon on X11 sessions. */
  gtk_window_set_icon_name(GTK_WINDOW(self), "org.gmaleksand.kpaint");

  self->cancellable = g_cancellable_new();
  self->history = kp_history_new(KP_HISTORY_DEFAULT_BUDGET);
  self->doc = kp_document_new(800, 600);
  self->jpeg_quality = 90;
  self->webp_quality = 80;
  self->pngquant_quality = 80;

  ensure_tool_icons();
  install_css();

  GtkWidget *toolbar_view = adw_toolbar_view_new();
  adw_application_window_set_content(ADW_APPLICATION_WINDOW(self), toolbar_view);

  /* --- header bar --- */
  GtkWidget *header = adw_header_bar_new();
  self->title = ADW_WINDOW_TITLE(adw_window_title_new(NULL, NULL));
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), GTK_WIDGET(self->title));

  adw_header_bar_pack_start(ADW_HEADER_BAR(header),
                            icon_button("document-new-symbolic", _("New"), "win.new"));
  adw_header_bar_pack_start(ADW_HEADER_BAR(header),
                            icon_button("document-open-symbolic", _("Open…"), "win.open"));
  adw_header_bar_pack_start(ADW_HEADER_BAR(header),
                            icon_button("document-save-symbolic", _("Save"), "win.save"));

  GdkRGBA white = color_to_rgba(kp_color_new(255, 255, 255, 255));
  GdkRGBA black = color_to_rgba(kp_color_new(0, 0, 0, 255));

  /* Colors live in the options bar next to the brush.
   *
   * Two things bite here. The dialog is a construct-only-ish property that the
   * button needs: pass NULL and every click answers "assertion
   * 'GTK_IS_COLOR_DIALOG (...)' failed". And gtk_color_dialog_button_new()
   * *steals* the reference it is handed (its body ends in
   * g_clear_object (&dialog)), so handing one dialog to two buttons leaves the
   * first with nothing and the second window teardown walks over the freed
   * object. Ref it per button. */
  self->color_dialog = gtk_color_dialog_new();
  gtk_color_dialog_set_with_alpha(self->color_dialog, FALSE);   /* paint colors are opaque */

  self->secondary_button = gtk_color_dialog_button_new(g_object_ref(self->color_dialog));
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(self->secondary_button), &white);
  gtk_widget_set_tooltip_text(self->secondary_button, _("Secondary color (right click)"));
  g_signal_connect(self->secondary_button, "notify::rgba", G_CALLBACK(on_secondary_color_changed), self);

  self->primary_button = gtk_color_dialog_button_new(g_object_ref(self->color_dialog));
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(self->primary_button), &black);
  gtk_widget_set_tooltip_text(self->primary_button, _("Primary color"));
  g_signal_connect(self->primary_button, "notify::rgba", G_CALLBACK(on_primary_color_changed), self);

  self->redo_button = icon_button("edit-redo-symbolic", _("Redo"), "win.redo");
  self->undo_button = icon_button("edit-undo-symbolic", _("Undo"), "win.undo");
  gtk_widget_set_name(self->redo_button, "kp-redo");
  gtk_widget_set_name(self->undo_button, "kp-undo");
  GtkWidget *menu_button = gtk_menu_button_new();
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
  gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button), build_menu());
  gtk_widget_set_tooltip_text(menu_button, _("Edit and Image"));
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), menu_button);

  adw_header_bar_pack_end(ADW_HEADER_BAR(header), self->redo_button);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), self->undo_button);

  /* Zoom lives in the status bar, as it does in KolourPaint. The header bar
   * was carrying too much: at a small window width the window controls went
   * negative ("reported min width -92" from GtkWindowControls). */

  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

  /* --- tool palette (left, two columns, icons: KolourPaint's shape) --- */
  GtkWidget *sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_add_css_class(sidebar, "kpaint-sidebar");
  /* Without this the sidebar inherits GTK's compute-from-content hexpand and a
   * GtkScale's generous natural width drags the palette out to half the window
   * (measured: 619px instead of 217px). */
  gtk_widget_set_hexpand(sidebar, FALSE);

  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 3);
  gtk_grid_set_row_spacing(GTK_GRID(grid), 3);

  int i = 0;
  for (const GList *l = kp_tools(); l; l = l->next, i++) {
    KpTool *t = l->data;

    GtkWidget *b = gtk_toggle_button_new();
    GtkWidget *img = gtk_image_new_from_icon_name(t->icon_name ? t->icon_name : "image-missing");
    gtk_image_set_pixel_size(GTK_IMAGE(img), 20);
    gtk_button_set_child(GTK_BUTTON(b), img);

    char *tip = t->shortcut ? g_strdup_printf(_("%s (Alt+%s)"), t->label, t->shortcut)
                            : g_strdup(t->label);
    gtk_widget_set_tooltip_text(b, tip);
    g_free(tip);

    gtk_actionable_set_action_name(GTK_ACTIONABLE(b), "win.tool");
    gtk_actionable_set_action_target(GTK_ACTIONABLE(b), "s", t->id);

    gtk_grid_attach(GTK_GRID(grid), b, i % KP_PALETTE_TOOL_COLUMNS, i / KP_PALETTE_TOOL_COLUMNS, 1, 1);
  }
  gtk_box_append(GTK_BOX(sidebar), grid);

  /* --- tool options (under the palette, as in KolourPaint) --- */
  GtkWidget *options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

  GtkWidget *brush_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *brush_label = gtk_label_new(_("Width"));
  gtk_widget_add_css_class(brush_label, "dim-label");
  GtkWidget *brush = gtk_spin_button_new_with_range(1, 64, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(brush), 3);
  gtk_widget_set_hexpand(brush, TRUE);
  gtk_widget_set_tooltip_text(brush, _("Brush width (px)"));
  gtk_widget_set_name(brush, "kp-brush-width");   /* also a CSS hook */
  g_signal_connect(brush, "value-changed", G_CALLBACK(on_brush_width_changed), self);
  gtk_box_append(GTK_BOX(brush_row), brush_label);
  gtk_box_append(GTK_BOX(brush_row), brush);
  gtk_box_append(GTK_BOX(options), brush_row);

  GtkWidget *sim_label = gtk_label_new(_("Color similarity"));
  gtk_widget_add_css_class(sim_label, "dim-label");
  gtk_widget_set_halign(sim_label, GTK_ALIGN_START);
  gtk_box_append(GTK_BOX(options), sim_label);

  GtkWidget *sim = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 255, 1);
  gtk_range_set_value(GTK_RANGE(sim), 0);
  gtk_widget_set_tooltip_text(sim,
    _("How far a pixel may be from the clicked color and still be filled or erased "
      "(KolourPaint's color similarity)"));
  gtk_widget_set_name(sim, "kp-similarity");
  g_signal_connect(sim, "value-changed", G_CALLBACK(on_similarity_changed), self);
  gtk_box_append(GTK_BOX(options), sim);

  GtkWidget *fill = gtk_check_button_new_with_label(_("Fill shapes"));
  gtk_widget_set_name(fill, "kp-fill-shapes");
  g_signal_connect(fill, "toggled", G_CALLBACK(on_fill_toggled), self);
  gtk_box_append(GTK_BOX(options), fill);

  /* --- text options: KolourPaint shows these only for the text tool --- */
  GtkWidget *text_opts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

  GtkWidget *family_label = gtk_label_new(_("Font"));
  gtk_widget_add_css_class(family_label, "dim-label");
  gtk_widget_set_halign(family_label, GTK_ALIGN_START);
  gtk_box_append(GTK_BOX(text_opts), family_label);

  self->font_family = gtk_drop_down_new_from_strings((const char *const *) font_families());
  gtk_widget_set_name(self->font_family, "kp-font-family");
  gtk_drop_down_set_enable_search(GTK_DROP_DOWN(self->font_family), TRUE);
  gtk_widget_set_tooltip_text(self->font_family, _("Font family"));
  g_signal_connect(self->font_family, "notify::selected", G_CALLBACK(on_font_family_changed), self);
  gtk_box_append(GTK_BOX(text_opts), self->font_family);

  GtkWidget *size_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *size_label = gtk_label_new(_("Size"));
  gtk_widget_add_css_class(size_label, "dim-label");
  self->font_size = gtk_spin_button_new_with_range(1, 72, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(self->font_size), 12);
  gtk_widget_set_hexpand(self->font_size, TRUE);
  gtk_widget_set_tooltip_text(self->font_size, _("Font size (points)"));
  gtk_widget_set_name(self->font_size, "kp-font-size");
  g_signal_connect(self->font_size, "value-changed", G_CALLBACK(on_font_size_changed), self);
  gtk_box_append(GTK_BOX(size_row), size_label);
  gtk_box_append(GTK_BOX(size_row), self->font_size);
  gtk_box_append(GTK_BOX(text_opts), size_row);

  gtk_widget_set_visible(text_opts, FALSE);
  self->text_options = text_opts;
  gtk_box_append(GTK_BOX(sidebar), text_opts);

  gtk_box_append(GTK_BOX(sidebar), options);

  /* --- color palette --- */
  GtkWidget *colors = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

  GtkWidget *current = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(current, "linked");
  gtk_box_append(GTK_BOX(current), self->secondary_button);
  gtk_box_append(GTK_BOX(current), self->primary_button);
  gtk_box_append(GTK_BOX(colors), current);

  GtkWidget *cells = gtk_grid_new();
  gtk_grid_set_column_spacing(GTK_GRID(cells), 1);
  gtk_grid_set_row_spacing(GTK_GRID(cells), 1);
  for (int col = 0; col < KP_PALETTE_COLUMNS; col++) {
    for (int row = 0; row < KP_PALETTE_ROWS; row++) {
      int idx = kp_palette_column_start[col] + row;
      if (idx >= kp_palette_column_start[col + 1])
        continue;   /* hue groups are shorter than the grey column */
      const KpPaletteColor *pc = &kp_palette[idx];
      gtk_grid_attach(GTK_GRID(cells),
                      color_cell(self, kp_color_new(pc->r, pc->g, pc->b, 255), pc->name),
                      col, row, 1, 1);
    }
  }
  gtk_box_append(GTK_BOX(colors), cells);

  gtk_box_append(GTK_BOX(sidebar), colors);

  /* --- canvas --- */
  self->canvas = KP_CANVAS(kp_canvas_new());
  self->scrolled = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->scrolled),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  /* No kinetic touch panning: its drag gesture steals the touch
   * sequence from the canvas, so a canvas zoomed past the viewport
   * panned instead of drawing (and at fit zoom the stroke arrived as
   * one straight line). Wheel, trackpad scroll, and scrollbars still
   * scroll, and the Hand tool pans by touch drag like by mouse. */
  gtk_scrolled_window_set_kinetic_scrolling(GTK_SCROLLED_WINDOW(self->scrolled), FALSE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(self->scrolled), GTK_WIDGET(self->canvas));

  /* A floor on the window size so an empty canvas never squeezes the sidebar.
   * (GtkWindowControls still measures negative once at startup, before the
   * first allocation - upstream noise, not something this floor can prevent.) */
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(self->scrolled), 320);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(self->scrolled), 200);

  self->toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
  adw_toast_overlay_set_child(self->toasts, self->scrolled);

  GtkWidget *workbench = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_vexpand(GTK_WIDGET(self->toasts), TRUE);
  gtk_widget_set_hexpand(GTK_WIDGET(self->toasts), TRUE);
  gtk_box_append(GTK_BOX(workbench), sidebar);
  gtk_box_append(GTK_BOX(workbench), GTK_WIDGET(self->toasts));

  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), workbench);

  g_signal_connect(self->canvas, "modified", G_CALLBACK(on_canvas_modified), self);
  g_signal_connect(self->canvas, "cursor-moved", G_CALLBACK(on_cursor_moved), self);
  g_signal_connect(self->canvas, "selection-changed", G_CALLBACK(on_selection_changed), self);
  g_signal_connect(self->canvas, "preview-changed", G_CALLBACK(on_preview_changed), self);
  g_signal_connect(self->canvas, "color-picked", G_CALLBACK(on_color_picked), self);
  g_signal_connect(self->canvas, "selection-context-menu",
                   G_CALLBACK(on_selection_context_menu), self);
  g_signal_connect(self->canvas, "canvas-resized", G_CALLBACK(on_canvas_resized), self);

  /* The polygon tool needs Enter / Backspace / Escape mid-shape. The canvas is
   * not focusable (the tools are driven by the pointer), so the window listens
   * in the bubble phase and hands the key to whatever tool is active - a
   * dialog's own entry sees the key first. */
  GtkEventController *keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_BUBBLE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), self);
  gtk_widget_add_controller(GTK_WIDGET(self), keys);
  g_signal_connect(self, "close-request", G_CALLBACK(on_close_request), self);
  g_signal_connect(self, "destroy", G_CALLBACK(on_window_destroy), self);

  /* --- status bar --- */
  GtkWidget *status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_set_margin_start(status, 12);
  gtk_widget_set_margin_end(status, 12);
  gtk_widget_set_margin_top(status, 4);
  gtk_widget_set_margin_bottom(status, 4);

  self->size_label = gtk_label_new("");
  gtk_widget_set_name(self->size_label, "kp-size");   /* also a CSS hook */
  self->cursor_label = gtk_label_new("");
  self->zoom_label = gtk_label_new("");
  self->history_label = gtk_label_new("");
  gtk_widget_set_name(self->history_label, "kp-history");   /* also a CSS hook */
  gtk_widget_add_css_class(self->size_label, "dim-label");
  gtk_widget_add_css_class(self->cursor_label, "dim-label");
  gtk_widget_add_css_class(self->history_label, "dim-label");
  gtk_label_set_width_chars(GTK_LABEL(self->zoom_label), 5);  /* 10% .. 1600% */

  GtkWidget *zoom_in = icon_button("zoom-in-symbolic", _("Zoom in (Ctrl++)"), "win.zoom-in");
  GtkWidget *zoom_out = icon_button("zoom-out-symbolic", _("Zoom out (Ctrl+-)"), "win.zoom-out");
  GtkWidget *zoom_fit = icon_button("view-restore-symbolic", _("Fit to Window (Ctrl+Shift+F)"), "win.zoom-fit");

  /* The current level is also the way to the ladder, the way KolourPaint's
   * editable zoom combobox is. */
  GtkWidget *zoom_level = gtk_menu_button_new();
  self->zoom_menu = zoom_level;
  gtk_menu_button_set_child(GTK_MENU_BUTTON(zoom_level), self->zoom_label);
  GMenuModel *zoom_model = zoom_menu_model();
  gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(zoom_level), zoom_model);
  g_object_unref(zoom_model);          /* the setter took its own ref */
  gtk_widget_set_tooltip_text(zoom_level, _("Zoom level"));

  GtkWidget *zoom_group = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(zoom_group, "linked");
  gtk_box_append(GTK_BOX(zoom_group), zoom_out);
  gtk_box_append(GTK_BOX(zoom_group), zoom_level);
  gtk_box_append(GTK_BOX(zoom_group), zoom_in);
  gtk_box_append(GTK_BOX(zoom_group), zoom_fit);

  gtk_box_append(GTK_BOX(status), zoom_group);
  gtk_box_append(GTK_BOX(status), self->size_label);
  gtk_box_append(GTK_BOX(status), self->cursor_label);
  gtk_box_append(GTK_BOX(status), self->history_label);
  adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(toolbar_view), status);

  /* --- actions --- */
  static const GActionEntry entries[] = {
    { "new",      action_new,   NULL, NULL, NULL, { 0 } },
    { "open",     action_open,  NULL, NULL, NULL, { 0 } },
    { "save",     action_save,  NULL, NULL, NULL, { 0 } },
    { "save-as",  action_save_as, NULL, NULL, NULL, { 0 } },
    { "undo",     action_undo,  NULL, NULL, NULL, { 0 } },
    { "redo",     action_redo,  NULL, NULL, NULL, { 0 } },
    { "zoom-in",     action_zoom,     NULL, NULL, NULL, { 0 } },
    { "zoom-out",    action_zoom,     NULL, NULL, NULL, { 0 } },
    { "zoom-actual", action_zoom,     NULL, NULL, NULL, { 0 } },
    { "zoom-fit",    action_zoom,     NULL, NULL, NULL, { 0 } },
    { "zoom-to",     action_zoom_to,  "x",  NULL, NULL, { 0 } },
    { "tool",     action_tool,  "s", "\"pen\"", NULL, { 0 } },
    { "select-all",       action_select_all,       NULL, NULL, NULL, { 0 } },
    { "deselect",         action_deselect,         NULL, NULL, NULL, { 0 } },
    { "copy",             action_copy,             NULL, NULL, NULL, { 0 } },
    { "cut",              action_cut,              NULL, NULL, NULL, { 0 } },
    { "paste",            action_paste,            NULL, NULL, NULL, { 0 } },
    { "delete-selection", action_delete_selection, NULL, NULL, NULL, { 0 } },
    { "crop",             action_crop,             NULL, NULL, NULL, { 0 } },
    { "flip",             action_flip,             "s",  NULL, NULL, { 0 } },
    { "rotate",           action_rotate,           "i",  NULL, NULL, { 0 } },
    { "rotate-90",        action_rotate_90,        NULL, NULL, NULL, { 0 } },
    { "rotate-180",       action_rotate_180,       NULL, NULL, NULL, { 0 } },
    { "rotate-270",       action_rotate_270,       NULL, NULL, NULL, { 0 } },
    { "rotate-dialog",    action_rotate_dialog,    NULL, NULL, NULL, { 0 } },
    { "skew",             action_skew,             NULL, NULL, NULL, { 0 } },
    { "resize",           action_resize,           NULL, NULL, NULL, { 0 } },
    { "auto-crop",        action_auto_crop,        NULL, NULL, NULL, { 0 } },
    { "invert",           action_invert,           NULL, NULL, NULL, { 0 } },
    { "grayscale",        action_grayscale,        NULL, NULL, NULL, { 0 } },
    { "black-white",      action_black_white,      NULL, NULL, NULL, { 0 } },
    { "blur",             action_blur,             NULL, NULL, NULL, { 0 } },
    { "clear",            action_clear,            NULL, NULL, NULL, { 0 } },
    { "more-effects",     action_more_effects,     NULL, NULL, NULL, { 0 } },
  };
  g_action_map_add_action_entries(G_ACTION_MAP(self), entries, G_N_ELEMENTS(entries), self);

  /* default tool: pen. activate (not change_state) so the handler runs and the
   * palette button lights up through the action state */
  GAction *tool_action = g_action_map_lookup_action(G_ACTION_MAP(self), "tool");
  if (tool_action)
    g_action_activate(tool_action, g_variant_new_string("pen"));

  kp_canvas_set_image(self->canvas, kp_document_image(self->doc));
  kp_canvas_set_history(self->canvas, self->history);
  update_title(self);
  update_status(self);
}

/* ------------------------------------------------------------- public */

GtkWidget *
kp_window_get_zoom_menu(KpWindow *window)
{
  return window->zoom_menu;
}

KpCanvas *
kp_window_get_canvas(KpWindow *window)
{
  return window->canvas;
}

AdwDialog *
kp_window_get_confirm_dialog(KpWindow *window)
{
  return window->confirm_dialog;
}

AdwDialog *
kp_window_get_effects_dialog(KpWindow *window)
{
  return window->effects_dialog;
}

KpDocument *
kp_window_get_document(KpWindow *window)
{
  return window->doc;
}

GtkWidget *
kp_window_new(AdwApplication *app)
{
  return g_object_new(KP_TYPE_WINDOW, "application", app, NULL);
}

static void
on_app_activate(GtkApplication *app, gpointer user_data)
{
  (void) user_data;
  GtkWidget *window = kp_window_new(ADW_APPLICATION(app));
  gtk_window_set_title(GTK_WINDOW(window), "KPaint");
  gtk_window_set_default_size(GTK_WINDOW(window), 1100, 760);
  gtk_window_present(GTK_WINDOW(window));
}

/* One window per file, and a blank window for a fileless launch. The
 * old handler reused the active window and loaded every file into it
 * in turn, so opening a second image (or relaunching, which the
 * desktop file's %U turns into an open with no files) just focused the
 * running window and replaced its document. */
static void
on_app_open(GtkApplication *app, GFile **files, gint n_files, gpointer user_data)
{
  (void) user_data;

  GtkWindow *last = NULL;
  for (gint i = 0; i < n_files; i++) {
    char *path = g_file_get_path(files[i]);
    if (!path)
      continue;   /* remote locations have no path to load from here */
    GtkWindow *window = GTK_WINDOW(kp_window_new(ADW_APPLICATION(app)));
    gtk_window_set_default_size(window, 1100, 760);
    kp_window_open_file(KP_WINDOW(window), path);
    g_free(path);
    last = window;
  }

  if (!last) {
    last = GTK_WINDOW(kp_window_new(ADW_APPLICATION(app)));
    gtk_window_set_default_size(last, 1100, 760);
  }
  gtk_window_present(last);
}

AdwApplication *
kp_app_new(void)
{
  /* NON_UNIQUE, deliberately: without it GIO keeps one primary instance
   * per application id, so launching KPaint again (or opening a file
   * with it) forwards to the running process and merely focuses its
   * window. KolourPaint runs side by side with itself, and so does this
   * - every launch is its own instance with its own windows. */
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint",
                                            G_APPLICATION_HANDLES_OPEN |
                                            G_APPLICATION_NON_UNIQUE);
  g_signal_connect(app, "activate", G_CALLBACK(on_app_activate), NULL);
  g_signal_connect(app, "open", G_CALLBACK(on_app_open), NULL);
  kp_window_set_accels(GTK_APPLICATION(app));
  return app;
}

void
kp_window_open_file(KpWindow *self, const char *path)
{
  g_return_if_fail(KP_IS_WINDOW(self));

  GError *error = NULL;
  KpDocument *doc = kp_document_load(path, &error);
  if (!doc) {
    adw_toast_overlay_add_toast(self->toasts,
                                adw_toast_new(g_strdup_printf(_("Could not open %s: %s"),
                                                               path, error ? error->message : "")));
    g_clear_error(&error);
    return;
  }

  set_document(self, doc);
  kp_canvas_fit(self->canvas, gtk_widget_get_width(self->scrolled),
                gtk_widget_get_height(self->scrolled));
}
