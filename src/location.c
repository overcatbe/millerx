/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* Suggestions in the location bar: type /home/mi/Do and what's on disk shows in a list under the
 * bar (Documents/, Downloads/), folders with their / at the end. Names matching what was typed come
 * first, then the same in any case; hidden ones only once the dot is typed. Only paths: /… or ~/…
 * (addresses like sftp:// or trash: get none). Tab fills in as far as all of them agree (one left:
 * all of it), as a shell does; a folder picked shows what's in it next. Enter stays the bar's own
 * (on_location). The folder is read once while you type in it; a folder on a network disk (NFS,
 * Samba, sshfs, millerX's own server mounts) is never read, so a dead server can't freeze the
 * window. The list itself is GTK's (GtkEntryCompletion). */
#include "millerx.h"
#include <dirent.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_NAMES 20000         /* a folder's names read, at most */
#define MAX_SHOWN 200           /* in the list (Tab still looks at all of them) */

typedef struct {
    char *name;                 /* as on disk, a folder with "/" after it */
    char *fold;                 /* casefolded, for "any case" */
} Name;

typedef struct {
    GtkEntry *entry;
    GtkListStore *store;
    char *dir_read;             /* the folder whose names are in names */
    GArray *names;              /* Name */
    GPtrArray *hits;            /* every match of the last text (char*, the whole path as typed) */
    guint exact;                /* how many of them, at the front, match in the case typed */
} Loc;

static void names_clear(Loc *l)
{
    for (guint i = 0; i < l->names->len; i++) {
        Name *n = &g_array_index(l->names, Name, i);
        g_free(n->name);
        g_free(n->fold);
    }
    g_array_set_size(l->names, 0);
}

static gint by_name(gconstpointer a, gconstpointer b)
{
    const Name *x = a, *y = b;
    int r = g_utf8_collate(x->fold, y->fold);
    return r ? r : strcmp(x->name, y->name);
}

/* the folder's names, once (until another folder is typed or the bar is left) */
static void read_dir(Loc *l, const char *dir)
{
    if (l->dir_read && !strcmp(l->dir_read, dir))
        return;
    g_free(l->dir_read);
    l->dir_read = g_strdup(dir);
    names_clear(l);
    if (path_on_network(dir))
        return;
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) && l->names->len < MAX_NAMES) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        if (!g_utf8_validate(e->d_name, -1, NULL))
            continue;                   /* a name the bar can't show can't be typed either */
        gboolean is_dir = e->d_type == DT_DIR;
        if (e->d_type == DT_LNK || e->d_type == DT_UNKNOWN) {   /* a link to a folder counts as one */
            char *full = g_build_filename(dir, e->d_name, NULL);
            struct stat st;
            is_dir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
            g_free(full);
        }
        Name n = { g_strconcat(e->d_name, is_dir ? "/" : "", NULL), g_utf8_casefold(e->d_name, -1) };
        g_array_append_val(l->names, n);
    }
    closedir(d);
    g_array_sort(l->names, by_name);
}

/* what was typed: the part up to its last / (as typed), the folder on disk, the name begun */
static gboolean split_typed(const char *t, char **typed_dir, char **dir, const char **part)
{
    const char *slash = strrchr(t, '/');
    if (!slash || !(t[0] == '/' || (t[0] == '~' && t[1] == '/')))
        return FALSE;                   /* only real paths: /… or ~/… */
    *typed_dir = g_strndup(t, slash - t + 1);
    const char *from = t[0] == '~' ? t + 1 : t;     /* ~/a/b: "/a" after the home */
    char *rest = g_strndup(from, slash - from);
    *dir = t[0] == '~' ? g_strconcat(g_get_home_dir(), rest, NULL) : g_strdup(*rest ? rest : "/");
    g_free(rest);
    *part = slash + 1;
    return TRUE;
}

/* the matches for the text now: into l->hits and the list's model */
static void refresh(Loc *l)
{
    g_ptr_array_set_size(l->hits, 0);
    l->exact = 0;
    gtk_list_store_clear(l->store);
    const char *t = gtk_entry_get_text(l->entry), *part;
    char *typed_dir, *dir;
    if (!split_typed(t, &typed_dir, &dir, &part))
        return;
    read_dir(l, dir);
    char *pfold = g_utf8_casefold(part, -1);
    size_t pl = strlen(part), fl = strlen(pfold);
    for (int pass = 0; pass < 2; pass++)            /* as typed first, then any case */
        for (guint i = 0; i < l->names->len; i++) {
            Name *n = &g_array_index(l->names, Name, i);
            if (n->name[0] == '.' && part[0] != '.')
                continue;                           /* hidden: only once the dot is typed */
            gboolean exact = !strncmp(n->name, part, pl);
            if (pass == 0 ? !exact : exact || strncmp(n->fold, pfold, fl))
                continue;
            g_ptr_array_add(l->hits, g_strconcat(typed_dir, n->name, NULL));
            if (pass == 0)
                l->exact++;
        }
    g_free(pfold);
    g_free(typed_dir);
    g_free(dir);
    if (l->hits->len == 1 && !strcmp(g_ptr_array_index(l->hits, 0), t))
        return;                                     /* typed out in full: nothing left to show */
    for (guint i = 0; i < l->hits->len && i < MAX_SHOWN; i++)
        gtk_list_store_insert_with_values(l->store, NULL, -1, 0, g_ptr_array_index(l->hits, i), -1);
}

static void on_changed(GtkEditable *e, Loc *l)
{
    if (!gtk_widget_has_focus(GTK_WIDGET(e))) {    /* the window writing where we are: no list */
        g_ptr_array_set_size(l->hits, 0);
        l->exact = 0;
        gtk_list_store_clear(l->store);
        return;
    }
    refresh(l);
}

/* Tab: as far as every match agrees (one: all of it); those in the case typed if there are any
 * (Doc: Documents/, not also documents-old/), as bash does. TRUE when there were matches (the
 * keys stay in the bar); none: Tab moves on as always */
static gboolean on_key(GtkWidget *entry, GdkEventKey *ev, Loc *l)
{
    (void) entry;
    if (ev->keyval != GDK_KEY_Tab && ev->keyval != GDK_KEY_KP_Tab)
        return FALSE;
    if (ev->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SHIFT_MASK))
        return FALSE;
    refresh(l);
    if (!l->hits->len)
        return FALSE;
    const char *t = gtk_entry_get_text(l->entry), *first = g_ptr_array_index(l->hits, 0);
    size_t common = strlen(first);
    guint n = l->exact ? l->exact : l->hits->len;
    for (guint i = 1; i < n; i++) {
        const char *h = g_ptr_array_index(l->hits, i);
        size_t k = 0;
        while (k < common && h[k] == first[k])
            k++;
        common = k;
    }
    while (common > 0 && (first[common] & 0xC0) == 0x80)
        common--;                                   /* never half a character */
    if (common > strlen(t)) {
        char *now = g_strndup(first, common);
        gtk_entry_set_text(l->entry, now);          /* "changed": the list follows */
        gtk_editable_set_position(GTK_EDITABLE(l->entry), -1);
        g_free(now);
    }
    return TRUE;
}

/* the bar left: read the folder again next time (it may have changed meanwhile) */
static gboolean on_focus_out(GtkWidget *entry, GdkEventFocus *ev, Loc *l)
{
    (void) entry;
    (void) ev;
    g_clear_pointer(&l->dir_read, g_free);
    names_clear(l);
    return FALSE;
}

/* a folder picked from the list: what's in it shows next. GTK doesn't look at the text it wrote
 * itself (its "changed" is blocked while it picks), so it's told once the pick is over */
static gboolean show_next(gpointer data)
{
    GtkWidget *entry = data;
    if (gtk_widget_has_focus(entry) && g_str_has_suffix(gtk_entry_get_text(GTK_ENTRY(entry)), "/"))
        g_signal_emit_by_name(entry, "changed");
    g_object_unref(entry);
    return G_SOURCE_REMOVE;
}

static gboolean on_picked(GtkEntryCompletion *c, GtkTreeModel *model, GtkTreeIter *iter, Loc *l)
{
    (void) c;
    (void) model;
    (void) iter;
    g_idle_add(show_next, g_object_ref(l->entry));
    return FALSE;                       /* GTK still writes the pick into the bar */
}

/* every match is shown: refresh() did the matching already */
static gboolean match_all(GtkEntryCompletion *c, const char *key, GtkTreeIter *iter, gpointer data)
{
    (void) c;
    (void) key;
    (void) iter;
    (void) data;
    return TRUE;
}

static void loc_free(gpointer data)
{
    Loc *l = data;
    names_clear(l);
    g_array_unref(l->names);
    g_ptr_array_unref(l->hits);
    g_object_unref(l->store);
    g_free(l->dir_read);
    g_free(l);
}

void location_suggest(GtkWidget *entry)
{
    Loc *l = g_new0(Loc, 1);
    l->entry = GTK_ENTRY(entry);
    l->store = gtk_list_store_new(1, G_TYPE_STRING);
    l->names = g_array_new(FALSE, FALSE, sizeof(Name));
    l->hits = g_ptr_array_new_with_free_func(g_free);
    g_object_set_data_full(G_OBJECT(entry), "millerx-location", l, loc_free);
    /* before the completion's own handlers: the model is filled before it looks, and Tab is ours
     * also while its list is open (it would move the focus away) */
    g_signal_connect(entry, "changed", G_CALLBACK(on_changed), l);
    g_signal_connect(entry, "key-press-event", G_CALLBACK(on_key), l);
    g_signal_connect(entry, "focus-out-event", G_CALLBACK(on_focus_out), l);

    GtkEntryCompletion *c = gtk_entry_completion_new();
    gtk_entry_completion_set_model(c, GTK_TREE_MODEL(l->store));
    gtk_entry_completion_set_text_column(c, 0);
    gtk_entry_completion_set_match_func(c, match_all, NULL, NULL);
    gtk_entry_completion_set_minimum_key_length(c, 1);
    gtk_entry_completion_set_popup_single_match(c, TRUE);
    g_signal_connect(c, "match-selected", G_CALLBACK(on_picked), l);
    gtk_entry_set_completion(GTK_ENTRY(entry), c);
    g_object_unref(c);
}
