/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* The trash: open it from the bookmarks menu, see where each item came from, put items back,
 * delete them for good, empty it. It shows the trash of every disk.
 *
 * Read by millerX itself, not through GVfs (0.9.2): with a desktop that doesn't run GVfs (IceWM from
 * .xinitrc, no D-Bus session: random_guy) trash:/// was simply empty. Moving into the trash was
 * always GLib's own (g_file_trash); reading it back is now ours too, the freedesktop way:
 *   - yours at home: ~/.local/share/Trash/{files,info}
 *   - on another disk: $top/.Trash/UID inside a sticky .Trash, or $top/.Trash-UID
 * Each item is files/NAME with info/NAME.trashinfo saying where it came from (Path=) and when
 * (DeletionDate=). The trash column lists the real files; trash:/// stays only as its name. */
#include "millerx.h"
#include <mntent.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

GFile *trash_root_file(void)
{
    return g_file_new_for_uri("trash:///");
}

gboolean trash_is_root(GFile *f)
{
    if (!f || !g_file_has_uri_scheme(f, "trash"))
        return FALSE;
    char *uri = g_file_get_uri(f);
    gboolean r = !strcmp(uri, "trash:///") || !strcmp(uri, "trash:");
    g_free(uri);
    return r;
}

static char *home_trash(void)
{
    return g_build_filename(g_get_user_data_dir(), "Trash", NULL);
}

/* the trash folder a path lies in (…/Trash for …/Trash/files/a/b), *rest = "a/b"; NULL if none.
 * Only by the names, no disk access: the trash folders themselves are checked where it matters. */
static char *item_dir(const char *path, const char **rest)
{
    if (!path)
        return NULL;
    char *home = home_trash();
    char *own = g_strdup_printf(".Trash-%u", (unsigned) getuid()), *uid = g_strdup_printf("%u", (unsigned) getuid());
    char *found = NULL;
    for (const char *p = strstr(path, "/files/"); p && !found; p = strstr(p + 1, "/files/")) {
        char *dir = g_strndup(path, (gsize) (p - path));
        char *base = g_path_get_basename(dir), *up = g_path_get_dirname(dir), *upb = g_path_get_basename(up);
        if (!strcmp(dir, home) || !strcmp(base, own) || (!strcmp(base, uid) && !strcmp(upb, ".Trash"))) {
            found = dir;
            dir = NULL;
            if (rest)
                *rest = p + strlen("/files/");
        }
        g_free(dir), g_free(base), g_free(up), g_free(upb);
    }
    g_free(home), g_free(own), g_free(uid);
    if (found && rest && !**rest)
        g_clear_pointer(&found, g_free);
    return found;
}

gboolean file_in_trash(GFile *f)
{
    if (!f)
        return FALSE;
    if (g_file_has_uri_scheme(f, "trash"))
        return TRUE;
    char *path = g_file_get_path(f);
    char *dir = item_dir(path, NULL);
    gboolean in = dir != NULL;
    g_free(dir);
    g_free(path);
    return in;
}

/* an item directly in the trash (not inside a trashed folder): only those can go back or be
 * deleted, the trash refuses the rest */
gboolean trash_top(GFile *f)
{
    if (f && g_file_has_uri_scheme(f, "trash")) {      /* an address from elsewhere (GVfs) */
        GFile *parent = g_file_get_parent(f);
        gboolean top = parent && trash_is_root(parent);
        g_clear_object(&parent);
        return top;
    }
    char *path = f ? g_file_get_path(f) : NULL;
    const char *rest = NULL;
    char *dir = item_dir(path, &rest);
    gboolean top = dir && !strchr(rest, '/');
    g_free(dir);
    g_free(path);
    return top;
}

/* a folder of the trash: a folder, yours, no link; on a disk closed to others too */
static gboolean dir_ok(const char *p, gboolean link_ok, gboolean closed)
{
    struct stat st;
    if ((link_ok ? stat(p, &st) : lstat(p, &st)) != 0)
        return FALSE;
    return S_ISDIR(st.st_mode) && st.st_uid == getuid() && (!closed || !(st.st_mode & 077));
}

static void add_dir(GPtrArray *a, GHashTable *seen, char *dir)
{
    struct stat st;
    char *key = stat(dir, &st) == 0 ? g_strdup_printf("%lu:%lu", (unsigned long) st.st_dev, (unsigned long) st.st_ino)
                                     : NULL;
    if (key && !g_hash_table_contains(seen, key)) {
        g_hash_table_add(seen, key);
        g_ptr_array_add(a, dir);
    } else {
        g_free(key);
        g_free(dir);
    }
}

/* network and system file systems are never looked into: a server that stopped answering would
 * hang the trash window, and nothing there is a trash of yours */
static const char *const NET_FS[] = { "nfs", "nfs4", "cifs", "smb3", "smbfs", "fuse.sshfs", "sshfs", "fuse.rclone",
                                      "9p", "afs", "ceph", "davfs", "fuse.curlftpfs", NULL };

static gboolean net_fs(const struct mntent *e)
{
    for (int i = 0; NET_FS[i]; i++)
        if (!strcmp(e->mnt_type, NET_FS[i]))
            return TRUE;
    return FALSE;
}

static gboolean fs_skipped(const struct mntent *e)
{
    if (net_fs(e))                      /* a network disk: looked at in a thread of its own (below) */
        return TRUE;
    static const char *const SKIP[] = { "fuse.gvfsd-fuse", "fuse.portal",
                                        "proc", "sysfs", "devtmpfs", "devpts", "cgroup", "cgroup2", "securityfs",
                                        "pstore", "bpf", "debugfs", "tracefs", "mqueue", "hugetlbfs", "configfs",
                                        "fusectl", "efivarfs", "autofs", "binfmt_misc", "squashfs", NULL };
    for (int i = 0; SKIP[i]; i++)
        if (!strcmp(e->mnt_type, SKIP[i]))
            return TRUE;
    return g_str_has_prefix(e->mnt_dir, "/proc") || g_str_has_prefix(e->mnt_dir, "/sys")
           || g_str_has_prefix(e->mnt_dir, "/dev");
}

/* a disk's trash folders of yours ($top/.Trash/UID in a sticky .Trash, $top/.Trash-UID) into a */
static void mount_trash(GPtrArray *a, GHashTable *seen, const char *top_dir)
{
    char uid[24], own[32];
    g_snprintf(uid, sizeof uid, "%u", (unsigned) getuid());
    g_snprintf(own, sizeof own, ".Trash-%u", (unsigned) getuid());
    char *top = g_build_filename(top_dir, ".Trash", NULL);
    struct stat st;
    if (lstat(top, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & S_ISVTX)) {
        char *u = g_build_filename(top, uid, NULL);
        if (dir_ok(u, FALSE, TRUE))
            add_dir(a, seen, u);
        else
            g_free(u);
    }
    g_free(top);
    char *o = g_build_filename(top_dir, own, NULL);
    if (dir_ok(o, FALSE, TRUE))
        add_dir(a, seen, o);
    else
        g_free(o);
}

/* ---- network disks (NFS, SMB, SSHFS …): their trash looked at in a thread of its own, so a server
 * that stopped answering never holds a window; what it found is kept (folders and items) and used
 * as it is. GLib's g_file_trash puts what's deleted there into that disk's .Trash-UID: without
 * this, the cat slept through it and the trash window never showed it (brobr). Looked at: when the
 * trash is watched again (start, a window back in front), after millerX moved something to the
 * trash, and every 30 seconds while a network disk is mounted. One look at a time. ---- */
static GMutex NET_LOCK;
static GPtrArray *NET_DIRS, *NET_ITEMS;    /* char*: the folders, their files/NAME */
static gint NET_BUSY;
static gboolean net_found(gpointer d);

static gboolean any_net_disk(void)       /* only /proc/self/mounts: no server asked */
{
    FILE *m = setmntent("/proc/self/mounts", "r");
    struct mntent e;
    char buf[4096];
    gboolean any = FALSE;
    while (m && !any && getmntent_r(m, &e, buf, sizeof buf))
        any = net_fs(&e);
    if (m)
        endmntent(m);
    return any;
}

static gpointer net_look(gpointer d)
{
    (void) d;
    GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free), *items = g_ptr_array_new_with_free_func(g_free);
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    FILE *m = setmntent("/proc/self/mounts", "r");
    struct mntent e;
    char buf[4096];
    while (m && getmntent_r(m, &e, buf, sizeof buf))
        if (net_fs(&e))
            mount_trash(dirs, seen, e.mnt_dir);    /* a dead server: only this thread waits */
    if (m)
        endmntent(m);
    g_hash_table_destroy(seen);
    for (guint i = 0; i < dirs->len; i++) {
        char *files = g_build_filename(dirs->pdata[i], "files", NULL);
        GDir *dd = g_dir_open(files, 0, NULL);
        const char *n;
        while (dd && (n = g_dir_read_name(dd)))
            g_ptr_array_add(items, g_build_filename(files, n, NULL));
        if (dd)
            g_dir_close(dd);
        g_free(files);
    }
    g_mutex_lock(&NET_LOCK);
    GPtrArray *od = NET_DIRS, *oi = NET_ITEMS;
    NET_DIRS = dirs, NET_ITEMS = items;
    g_mutex_unlock(&NET_LOCK);
    if (od)
        g_ptr_array_unref(od);
    if (oi)
        g_ptr_array_unref(oi);
    g_atomic_int_set(&NET_BUSY, 0);
    g_idle_add(net_found, NULL);        /* the windows' trash buttons, in the main thread */
    return NULL;
}

void trash_net_look(void)
{
    if (!any_net_disk()) {              /* none (any more): nothing kept */
        g_mutex_lock(&NET_LOCK);
        gboolean had = (NET_DIRS && NET_DIRS->len) || (NET_ITEMS && NET_ITEMS->len);
        g_clear_pointer(&NET_DIRS, g_ptr_array_unref);
        g_clear_pointer(&NET_ITEMS, g_ptr_array_unref);
        g_mutex_unlock(&NET_LOCK);
        if (had)
            g_idle_add(net_found, NULL);
        return;
    }
    if (!g_atomic_int_compare_and_exchange(&NET_BUSY, 0, 1))
        return;                         /* one look at a time (a hung one stays the only one) */
    GThread *t = g_thread_try_new("millerx-net-trash", net_look, NULL, NULL);
    if (t)
        g_thread_unref(t);
    else
        g_atomic_int_set(&NET_BUSY, 0);
}

/* the network disks' as found last: copies, no server asked */
static void net_add(GPtrArray *to, gboolean items)
{
    g_mutex_lock(&NET_LOCK);
    GPtrArray *from = items ? NET_ITEMS : NET_DIRS;
    for (guint i = 0; from && i < from->len; i++)
        if (items)
            g_ptr_array_add(to, g_file_new_for_path(from->pdata[i]));
        else
            g_ptr_array_add(to, g_strdup(from->pdata[i]));
    g_mutex_unlock(&NET_LOCK);
}

/* your trash folders on this computer's own disks (home first): read now */
static GPtrArray *local_dirs(void)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    char *home = home_trash();
    if (dir_ok(home, TRUE, FALSE))
        add_dir(a, seen, home);
    else
        g_free(home);
    FILE *m = setmntent("/proc/self/mounts", "r");
    struct mntent e;
    char buf[4096];
    while (m && getmntent_r(m, &e, buf, sizeof buf))
        if (!fs_skipped(&e))
            mount_trash(a, seen, e.mnt_dir);
    if (m)
        endmntent(m);
    g_hash_table_destroy(seen);
    return a;
}

GPtrArray *trash_local_dirs(void)
{
    return local_dirs();
}

/* every trash folder of yours: home first, then each disk's, the network disks' as found last */
GPtrArray *trash_dirs(void)
{
    GPtrArray *a = local_dirs();
    net_add(a, FALSE);
    return a;
}

/* everything right in the trash (files/NAME of every trash folder) */
GPtrArray *trash_items(void)
{
    GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
    GPtrArray *dirs = local_dirs();
    for (guint i = 0; i < dirs->len; i++) {
        char *files = g_build_filename(dirs->pdata[i], "files", NULL);
        GDir *d = g_dir_open(files, 0, NULL);
        const char *n;
        while (d && (n = g_dir_read_name(d))) {
            char *p = g_build_filename(files, n, NULL);
            g_ptr_array_add(items, g_file_new_for_path(p));
            g_free(p);
        }
        if (d)
            g_dir_close(d);
        g_free(files);
    }
    g_ptr_array_unref(dirs);
    net_add(items, TRUE);               /* the network disks': as found last */
    return items;
}

guint trash_count(void)
{
    GPtrArray *items = trash_items();
    guint n = items->len;
    g_ptr_array_unref(items);
    return n;
}

/* the trash's icon (Settings → Trash): millerX's cats, asleep when it's empty and being sick when
 * it's full (symbolic: the theme colours them), or the theme's bin */
const char *trash_icon(guint n)
{
    if (LOOK.trash_cat)
        return n ? "millerx-trash-cat-full-symbolic" : "millerx-trash-cat-symbolic";
    return n ? "user-trash-full" : "user-trash";
}

/* ---- the trash watched: every window's trash button follows it (something trashed here, by
 * another program, emptied) ---- */
static GPtrArray *WATCH;               /* GFileMonitor*, one per trash folder's files/ */
static guint WATCH_IDLE;
static GtkApplication *WATCH_APP;

static gboolean watch_idle(gpointer d)
{
    (void) d;
    WATCH_IDLE = 0;
    for (GList *l = gtk_application_get_windows(WATCH_APP); l; l = l->next) {
        Win *w = g_object_get_data(G_OBJECT(l->data), "millerx-win");
        if (w && !w->dead)
            win_trash_button_update(w);
    }
    return G_SOURCE_REMOVE;
}

static gboolean net_found(gpointer d)
{
    (void) d;
    if (WATCH_APP && !WATCH_IDLE)
        WATCH_IDLE = g_timeout_add(50, watch_idle, NULL);
    return G_SOURCE_REMOVE;
}

static gboolean net_tick(gpointer d)
{
    (void) d;
    trash_net_look();
    return G_SOURCE_CONTINUE;
}

static void watch_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent ev, gpointer d)
{
    (void) m; (void) f; (void) o; (void) ev; (void) d;
    if (!WATCH_IDLE)                    /* many at once (emptying): one look afterwards */
        WATCH_IDLE = g_timeout_add(300, watch_idle, NULL);
}

void trash_watch(GtkApplication *app)
{
    WATCH_APP = app;
    if (WATCH)
        g_ptr_array_unref(WATCH);       /* again: a disk with its own trash may have come or gone */
    WATCH = g_ptr_array_new_with_free_func(g_object_unref);
    static guint tick;
    if (!tick)
        tick = g_timeout_add_seconds(30, net_tick, NULL);
    trash_net_look();
    GPtrArray *dirs = local_dirs();     /* watched: this computer's disks only (a dead server never holds us) */
    for (guint i = 0; i < dirs->len; i++) {
        char *p = g_build_filename(dirs->pdata[i], "files", NULL);
        GFile *f = g_file_new_for_path(p);
        GFileMonitor *m = g_file_monitor_directory(f, G_FILE_MONITOR_NONE, NULL, NULL);
        if (m) {
            g_signal_connect(m, "changed", G_CALLBACK(watch_changed), NULL);
            g_ptr_array_add(WATCH, m);
        }
        g_object_unref(f);
        g_free(p);
    }
    g_ptr_array_unref(dirs);
}

/* the .trashinfo of an item right in the trash; NULL for anything else */
static char *info_path(GFile *f, char **dir_out)
{
    char *path = g_file_get_path(f);
    const char *rest = NULL;
    char *dir = item_dir(path, &rest);
    char *info = NULL;
    if (dir && !strchr(rest, '/')) {
        char *name = g_strconcat(rest, ".trashinfo", NULL);
        info = g_build_filename(dir, "info", name, NULL);
        g_free(name);
    }
    if (dir_out && info)
        *dir_out = g_strdup(dir);
    g_free(dir);
    g_free(path);
    return info;
}

/* Where a trashed item came from and when it went, from its .trashinfo. Path= is %-escaped; on a
 * disk it may be relative to that disk's top. FALSE: not right in a trash, or nothing readable. */
gboolean trash_item_info(GFile *f, char **orig, char **when)
{
    char *dir = NULL, *info = info_path(f, &dir);
    char *text = NULL;
    gsize len = 0;
    struct stat st;
    gboolean ok = FALSE;
    if (orig)
        *orig = NULL;
    if (when)
        *when = NULL;
    /* a plain small file of its own, never a link or a pipe someone left there */
    if (info && lstat(info, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < 65536
        && g_file_get_contents(info, &text, &len, NULL)) {
        GKeyFile *kf = g_key_file_new();
        if (g_key_file_load_from_data(kf, text, len, G_KEY_FILE_NONE, NULL)) {
            char *p = g_key_file_get_string(kf, "Trash Info", "Path", NULL);
            char *d = g_key_file_get_string(kf, "Trash Info", "DeletionDate", NULL);
            char *un = p ? g_uri_unescape_string(p, NULL) : NULL;
            char *home = home_trash();
            if (un && un[0] != '/' && strcmp(dir, home)) {   /* relative: from the disk's top */
                char *top = g_path_get_dirname(dir);
                char *tb = g_path_get_basename(top);
                if (!strcmp(tb, ".Trash")) {                 /* $top/.Trash/UID */
                    char *t2 = g_path_get_dirname(top);
                    g_free(top);
                    top = t2;
                }
                char *abs = g_build_filename(top, un, NULL);
                g_free(un);
                un = abs;
                g_free(top);
                g_free(tb);
            }
            if (un && un[0] == '/') {
                ok = TRUE;
                if (orig)
                    *orig = g_strdup(un);
                if (when)
                    *when = g_strdup(d);
            }
            g_free(home), g_free(un), g_free(p), g_free(d);
        }
        g_key_file_unref(kf);
    }
    g_free(text);
    g_free(info);
    g_free(dir);
    return ok;
}

/* what the trash column shows for an item: its own name (not files/'s "name.2"), deleted when */
GFileInfo *trash_query(GFile *f)
{
    GFileInfo *fi = g_file_query_info(f, ATTRS, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    char *orig = NULL, *when = NULL;
    if (fi && trash_item_info(f, &orig, &when)) {
        char *b = g_path_get_basename(orig);
        char *shown = g_filename_display_name(b);
        g_file_info_set_display_name(fi, shown);
        if (when)
            g_file_info_set_attribute_string(fi, G_FILE_ATTRIBUTE_TRASH_DELETION_DATE, when);
        g_free(shown);
        g_free(b);
    }
    g_free(orig);
    g_free(when);
    return fi;
}

/* the item's own .trashinfo goes when the item does */
static void trash_forget(GFile *f)
{
    char *info = info_path(f, NULL);
    if (info)
        unlink(info);
    g_free(info);
}

/* deleted for good: a trashed item and its .trashinfo, or something inside a trashed folder */
gboolean trash_delete(GFile *f, GCancellable *cancel, GError **err)
{
    if (g_file_has_uri_scheme(f, "trash"))         /* an address from elsewhere: GVfs' own way */
        return g_file_delete(f, cancel, err);
    gboolean top = trash_top(f);
    if (!delete_tree(f, cancel, err))
        return FALSE;
    if (top)
        trash_forget(f);
    return TRUE;
}

/* the address the location bar shows: trash:///name/inside (the name it had, not files/'s) */
char *trash_shown(GFile *f)
{
    if (trash_is_root(f))
        return g_strdup("trash:///");
    char *path = f ? g_file_get_path(f) : NULL;
    const char *rest = NULL;
    char *dir = item_dir(path, &rest);
    char *out = NULL;
    if (dir) {
        const char *slash = strchr(rest, '/');
        char *topname = g_strndup(rest, slash ? (gsize) (slash - rest) : strlen(rest));
        char *topfile = g_build_filename(dir, "files", topname, NULL);
        GFile *tf = g_file_new_for_path(topfile);
        char *orig = NULL;
        char *shown = trash_item_info(tf, &orig, NULL) ? g_path_get_basename(orig) : g_strdup(topname);
        out = g_strconcat("trash:///", shown, slash ? slash : "", NULL);
        char *disp = g_filename_display_name(out);
        g_free(out);
        out = disp;
        g_free(orig), g_free(shown);
        g_object_unref(tf);
        g_free(topfile);
        g_free(topname);
    }
    g_free(dir);
    g_free(path);
    return out;
}

/* opening something inside the trash: the names to pick from the trash column on */
GPtrArray *trash_chain(GFile *f)
{
    char *path = g_file_get_path(f);
    const char *rest = NULL;
    char *dir = item_dir(path, &rest);
    GPtrArray *chain = NULL;
    if (dir) {
        chain = g_ptr_array_new_with_free_func(g_free);
        char **parts = g_strsplit(rest, "/", -1);
        for (int i = 0; parts[i]; i++) {
            if (!*parts[i])
                continue;
            if (!chain->len) {              /* the first is shown by the name it had */
                char *topfile = g_build_filename(dir, "files", parts[i], NULL);
                GFile *tf = g_file_new_for_path(topfile);
                char *orig = NULL;
                char *b = trash_item_info(tf, &orig, NULL) ? g_path_get_basename(orig) : g_strdup(parts[i]);
                g_ptr_array_add(chain, g_filename_display_name(b));
                g_free(b), g_free(orig);
                g_object_unref(tf);
                g_free(topfile);
            } else {
                g_ptr_array_add(chain, g_filename_display_name(parts[i]));
            }
        }
        g_strfreev(parts);
    }
    g_free(dir);
    g_free(path);
    return chain;
}

/* Before an item goes back: can where it lies and where it says it came from be believed? A stick
 * can bring a .Trash-1000 that isn't yours, or a .trashinfo whose Path= says ~/.config/autostart/…
 * or ../../, and Put back would write the item there. So:
 *   - the trash folder the item really lies in is yours: the home's, or on a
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
        char *orig = NULL;
        if (!trash_item_info(l->data, &orig, NULL)) {
            char *b = g_file_get_basename(l->data);
            char *m = g_strdup_printf("%s\n\n%s", b, _("It doesn't say where it came from."));
            win_error(w, _("Not put back"), m);
            g_free(m);
            g_free(b);
            continue;
        }
        char *item = g_file_get_path(l->data);
        const char *why = restore_refused(item, orig);
        g_free(item);
        if (why) {
            char *m = g_strdup_printf("%s\n\n%s", orig, why);
            win_error(w, _("Not put back"), m);
            g_free(m);
            g_free(orig);
            continue;
        }
        char *info = info_path(l->data, NULL);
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
                g_free(orig);
                g_free(info);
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
        if (go && !err && g_file_move(l->data, dest, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, &err)) {
            done++;
            if (info)
                unlink(info);               /* back where it was: its note in the trash goes */
        }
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
        g_free(orig);
        g_free(info);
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
    GPtrArray *items = trash_items();
    for (guint i = 0; i < items->len; i++) {
        if (trash_delete(items->pdata[i], cancel, NULL))
            e->removed++;
        else
            e->failed++;
    }
    g_ptr_array_unref(items);
    /* notes whose item is gone already (dragged out of the trash, deleted by hand) */
    GPtrArray *dirs = trash_dirs();
    for (guint i = 0; i < dirs->len; i++) {
        char *infos = g_build_filename(dirs->pdata[i], "info", NULL);
        GDir *d = g_dir_open(infos, 0, NULL);
        const char *n;
        while (d && (n = g_dir_read_name(d))) {
            if (!g_str_has_suffix(n, ".trashinfo"))
                continue;
            char *name = g_strndup(n, strlen(n) - strlen(".trashinfo"));
            char *item = g_build_filename(dirs->pdata[i], "files", name, NULL);
            struct stat st;
            if (lstat(item, &st) != 0) {
                char *ip = g_build_filename(infos, n, NULL);
                unlink(ip);
                g_free(ip);
            }
            g_free(item);
            g_free(name);
        }
        if (d)
            g_dir_close(d);
        g_free(infos);
    }
    g_ptr_array_unref(dirs);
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
    guint n = trash_count();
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
