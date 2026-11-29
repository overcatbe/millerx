/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* The trash (trash:///, through GIO): open it from the bookmarks menu, see where each item came
 * from, put items back, delete them for good, empty it. It shows the trash of every disk. */
#include "millerx.h"
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

gboolean file_in_trash(GFile *f)
{
    return f && g_file_has_uri_scheme(f, "trash");
}

/* an item directly in the trash (not inside a trashed folder): only those can go back or be
 * deleted, the trash refuses the rest */
gboolean trash_top(GFile *f)
{
    GFile *parent = g_file_get_parent(f);
    char *uri = parent ? g_file_get_uri(parent) : NULL;
    gboolean top = uri && (!strcmp(uri, "trash:///") || !strcmp(uri, "trash:"));
    g_free(uri);
    g_clear_object(&parent);
    return top;
}

/* Before an item goes back: can where it lies and where it says it came from be believed? GVfs
 * reads every disk's .Trash-UID and every .trashinfo in it; a stick can bring a .Trash-1000 that
 * isn't yours, or a .trashinfo whose Path= says ~/.config/autostart/… or ../../, and Put back would
 * write the item there. So, whatever GVfs does itself:
 *   - the trash folder the item really lies in (standard::target-uri) is yours: the home's, or on a
 *     disk a .Trash-UID that is no link, yours and closed to others (0700), or .Trash/UID inside a
 *     sticky .Trash (the freedesktop spec's checks)
 *   - the original path has no . or .. folder, and for a disk's trash it is on that disk
 * NULL: fine; else why not (for the message). */
static const char *restore_refused(const char *item, const char *orig)
{
    if (!orig || orig[0] != '/' || strpbrk(orig, "\n\r"))
        return _("It doesn't say where it came from.");
    char **parts = g_strsplit(orig, "/", -1);
    gboolean dots = FALSE;
    for (int i = 0; parts[i]; i++)
        if (!strcmp(parts[i], ".") || !strcmp(parts[i], ".."))
            dots = TRUE;
    g_strfreev(parts);
    if (dots)
        return _("Where it says it came from leads somewhere else (. or ..).");
    if (!item)
        return _("Where it lies in the trash can't be found out.");
    /* the trash folder: what's above files/ */
    const char *f = g_strrstr(item, "/files/");
    if (!f)
        return _("Where it lies in the trash can't be found out.");
    char *trash = g_strndup(item, (gsize) (f - item));
    char *home_trash = g_build_filename(g_get_user_data_dir(), "Trash", NULL);
    const char *why = NULL;
    struct stat st, top_st;
    if (!strcmp(trash, home_trash)) {
        if (stat(trash, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid())
            why = _("The trash it lies in isn't yours.");
    } else {
        char *base = g_path_get_basename(trash), *up = g_path_get_dirname(trash), *top = NULL;
        char *own = g_strdup_printf(".Trash-%u", (unsigned) getuid()), *uid = g_strdup_printf("%u", (unsigned) getuid());
        if (!strcmp(base, own)) {
            top = g_strdup(up);
        } else if (!strcmp(base, uid) && g_str_has_suffix(up, "/.Trash")) {
            if (lstat(up, &top_st) != 0 || !S_ISDIR(top_st.st_mode) || !(top_st.st_mode & S_ISVTX))
                why = _("The trash it lies in isn't yours.");
            top = g_path_get_dirname(up);
        } else {
            why = _("The trash it lies in isn't yours.");
        }
        if (!why && (lstat(trash, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077)))
            why = _("The trash it lies in isn't yours.");
        if (!why && top && strcmp(top, "/")) {
            size_t tl = strlen(top);
            if (strncmp(orig, top, tl) || orig[tl] != '/')
                why = _("It says it came from another disk than the one its trash is on.");
        }
        g_free(base), g_free(up), g_free(top), g_free(own), g_free(uid);
    }
    g_free(trash);
    g_free(home_trash);
    return why;
}

/* Put items back where they were deleted from. The folder they came from is made again if it is
 * gone; something new in their place goes through the usual question (skip, keep both, replace). */
void win_restore(Win *w, GList *files)
{
    guint done = 0;
    gboolean for_all = FALSE;
    Choice all = CH_SKIP;
    for (GList *l = files; l; l = l->next) {
        GFileInfo *fi = g_file_query_info(l->data, "trash::orig-path,standard::target-uri", G_FILE_QUERY_INFO_NONE,
                                          NULL, NULL);
        const char *orig = fi ? g_file_info_get_attribute_byte_string(fi, "trash::orig-path") : NULL;
        if (!orig) {
            g_clear_object(&fi);
            continue;
        }
        const char *target = g_file_info_get_attribute_string(fi, "standard::target-uri");
        char *item = target ? g_filename_from_uri(target, NULL, NULL) : NULL;
        const char *why = restore_refused(item, orig);
        g_free(item);
        if (why) {
            char *m = g_strdup_printf("%s\n\n%s", orig, why);
            win_error(w, _("Not put back"), m);
            g_free(m);
            g_object_unref(fi);
            continue;
        }
        GFile *dest = g_file_new_for_path(orig);
        GFile *parent = g_file_get_parent(dest);
        GError *err = NULL;
        if (parent && !g_file_query_exists(parent, NULL))
            g_file_make_directory_with_parents(parent, NULL, NULL);
        gboolean go = TRUE;
        GFile *aside = NULL;                /* Replace: the old one waits here until the new one is in */
        if (g_file_query_exists(dest, NULL)) {
            Choice ch = for_all ? all : dialog_conflict(w, l->data, dest, FALSE, &for_all);
            if (for_all)
                all = ch;
            if (ch == CH_CANCEL) {
                g_object_unref(dest);
                g_clear_object(&parent);
                g_object_unref(fi);
                break;
            }
            if (ch == CH_SKIP)
                go = FALSE;
            else if (ch == CH_BOTH) {
                char *base = g_file_get_basename(dest);
                g_object_unref(dest);
                dest = unique_child(parent, base);
                g_free(base);
            } else {
                /* Replace: renamed aside in the same folder (instant), deleted only once the trashed
                 * one is in its place; if that move fails, the old one comes back */
                char *base = g_file_get_basename(dest);
                char *hidden = g_strconcat(".millerx-replaced-", base, NULL);
                aside = unique_child(parent, hidden);
                if (!g_file_move(dest, aside, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, &err)) {
                    g_clear_object(&aside);
                    go = FALSE;
                }
                g_free(hidden);
                g_free(base);
            }
        }
        if (go && !err && g_file_move(l->data, dest, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, &err))
            done++;
        if (aside) {
            if (!err)
                delete_tree(aside, NULL, NULL);
            else
                g_file_move(aside, dest, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, NULL);
            g_object_unref(aside);
        }
        if (err) {
            char *p = file_path(dest);
            char *m = g_strdup_printf("%s: %s", p, err->message);
            win_error(w, _("Couldn't put it back"), m);
            g_free(m);
            g_free(p);
            g_error_free(err);
        }
        g_object_unref(dest);
        g_clear_object(&parent);
        g_object_unref(fi);
    }
    if (done)
        win_status(w, ngettext("%u item put back where it was", "%u items put back where they were", done), done);
}

/* ---- emptying: on a worker, every item in the trash (of every disk) ------------------------------ */
typedef struct {
    Win *w;
    guint removed, failed;
} Empty;

static void empty_work(GTask *t, gpointer src, gpointer data, GCancellable *cancel)
{
    Empty *e = data;
    GFile *trash = g_file_new_for_uri("trash:///");
    GFileEnumerator *en = g_file_enumerate_children(trash, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                                    cancel, NULL);
    GFileInfo *fi;
    while (en && (fi = g_file_enumerator_next_file(en, cancel, NULL))) {
        GFile *f = g_file_get_child(trash, g_file_info_get_name(fi));
        if (g_file_delete(f, cancel, NULL))   /* the trash removes a whole trashed folder at once */
            e->removed++;
        else
            e->failed++;
        g_object_unref(f);
        g_object_unref(fi);
    }
    g_clear_object(&en);
    g_object_unref(trash);
    g_task_return_boolean(t, TRUE);
}

static void empty_done(GObject *src, GAsyncResult *res, gpointer data)
{
    Empty *e = data;
    if (!e->w->dead) {
        if (e->failed)
            win_status(e->w, ngettext("Trash emptied: %u item deleted, %u couldn't be",
                                      "Trash emptied: %u items deleted, %u couldn't be", e->removed),
                       e->removed, e->failed);
        else
            win_status(e->w, ngettext("Trash emptied: %u item deleted", "Trash emptied: %u items deleted", e->removed),
                       e->removed);
    }
    win_unref(e->w);
    g_free(e);
}

void win_empty_trash(Win *w)
{
    GFile *trash = g_file_new_for_uri("trash:///");
    GFileInfo *fi = g_file_query_info(trash, "trash::item-count", G_FILE_QUERY_INFO_NONE, NULL, NULL);
    guint n = fi ? g_file_info_get_attribute_uint32(fi, "trash::item-count") : 0;
    g_clear_object(&fi);
    g_object_unref(trash);
    if (!n) {
        win_status(w, _("The trash is empty"));
        return;
    }
    char *msg = g_strdup_printf(ngettext("The %u item in the trash is deleted for good, on every disk. "
                                         "This can't be undone.",
                                         "All %u items in the trash are deleted for good, on every disk. "
                                         "This can't be undone.", n), n);
    gboolean ok = win_confirm(w, _("Empty the trash?"), msg, _("Empty trash"));
    g_free(msg);
    if (!ok)
        return;
    Empty *e = g_new0(Empty, 1);
    e->w = win_ref(w);
    win_status(w, _("Emptying the trash…"));
    GTask *t = g_task_new(NULL, NULL, empty_done, e);
    g_task_set_task_data(t, e, NULL);
    g_task_run_in_thread(t, empty_work);
    g_object_unref(t);
}

/* ---- the trash's own right-click menu ---------------------------------------------------------- */
typedef struct {
    Win *w;
    GList *files;
} TAct;

static void tact_free(gpointer data, GClosure *cl)
{
    TAct *a = data;
    g_list_free_full(a->files, g_object_unref);
    win_unref(a->w);
    g_free(a);
}

static void on_restore(GtkMenuItem *mi, TAct *a)
{
    if (!a->w->dead)
        win_restore(a->w, a->files);
}

static void on_delete(GtkMenuItem *mi, TAct *a)
{
    if (!a->w->dead)
        win_delete_forever(a->w, a->files);
}

static void on_empty(GtkMenuItem *mi, TAct *a)
{
    if (!a->w->dead)
        win_empty_trash(a->w);
}

static void titem(GtkWidget *menu, Win *w, GList *files, const char *label, const char *accel, GCallback cb,
                  gboolean sensitive)
{
    GtkWidget *mi = gtk_menu_item_new_with_label(label);
    if (accel) {
        guint key;
        GdkModifierType mods;
        gtk_accelerator_parse(accel, &key, &mods);
        gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(mi))), key, mods);
    }
    gtk_widget_set_sensitive(mi, sensitive);
    TAct *a = g_new0(TAct, 1);
    a->w = win_ref(w);
    a->files = g_list_copy_deep(files, obj_copy, NULL);
    g_signal_connect_data(mi, "activate", cb, a, tact_free, 0);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
}

static gboolean menu_gone(gpointer m)
{
    gtk_widget_destroy(m);
    return G_SOURCE_REMOVE;
}

static void on_deactivate(GtkMenuShell *m, gpointer d)
{
    g_idle_add(menu_gone, m);            /* after the item's "activate" ran */
}

void trash_menu(Win *w, Column *c, GdkEventButton *ev)
{
    GList *files = column_selected_files(c);
    gboolean top = files != NULL;
    for (GList *l = files; l; l = l->next)
        top = top && trash_top(l->data);
    GtkWidget *menu = gtk_menu_new();
    if (files) {
        titem(menu, w, files, _("Put back"), NULL, G_CALLBACK(on_restore), top);
        titem(menu, w, files, _("Delete permanently…"), "Delete", G_CALLBACK(on_delete), top);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    }
    titem(menu, w, NULL, _("Empty trash…"), NULL, G_CALLBACK(on_empty), TRUE);
    gtk_widget_show_all(menu);
    gtk_menu_attach_to_widget(GTK_MENU(menu), c->view, NULL);
    g_signal_connect(menu, "deactivate", G_CALLBACK(on_deactivate), NULL);
    if (ev)
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *) ev);
    else
        gtk_menu_popup_at_widget(GTK_MENU(menu), c->view, GDK_GRAVITY_CENTER, GDK_GRAVITY_NORTH_WEST, NULL);
    g_list_free_full(files, g_object_unref);
}
