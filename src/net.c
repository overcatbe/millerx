/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* Network places without GVfs (Mi, 2026-11-29): sftp://, smb:// and rsh:// through millerx-mount,
 * which mounts them as folders every program can open ($XDG_RUNTIME_DIR/millerx/net/…).
 *
 * The connections you set up (Settings → Network) live in ~/.config/millerx/servers (0600, never a
 * password in it); their passwords in servers.pw (netstore.c, behind the master password). The
 * servers ~/.ssh/config names show in the Computer column by themselves (git hosts hidden), and any
 * of them can be hidden. millerx-mount gets a password on its stdin, never in argv; what ssh asks
 * besides (a new server's fingerprint, a key's passphrase) comes back as `millerx --askpass`. */
#include "millerx.h"
#include <string.h>
#include <strings.h>
#include <mntent.h>
#include <unistd.h>
#include <sys/stat.h>

/* ---- the connections file -------------------------------------------------------------------- */
static char *servers_file(void)
{
    return g_build_filename(g_get_user_config_dir(), "millerx", "servers", NULL);
}

static GKeyFile *servers_load(void)
{
    GKeyFile *kf = g_key_file_new();
    char *f = servers_file();
    g_key_file_load_from_file(kf, f, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_free(f);
    return kf;
}

static gboolean servers_save(GKeyFile *kf, GError **err)
{
    char *f = servers_file(), *dir = g_path_get_dirname(f);
    g_mkdir_with_parents(dir, 0700);
    gsize len = 0;
    char *data = g_key_file_to_data(kf, &len, NULL);
    gboolean ok = g_file_set_contents_full(f, data, (gssize) len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
    g_free(data);
    g_free(dir);
    g_free(f);
    return ok;
}

void net_conn_free(NetConn *c)
{
    if (!c)
        return;
    g_free(c->id);
    g_free(c->name);
    g_free(c->type);
    g_free(c->host);
    g_free(c->user);
    g_free(c->folder);
    g_free(c->share);
    g_free(c->domain);
    g_free(c->keyfile);
    g_free(c);
}

NetConn *net_conn_copy(const NetConn *c)
{
    NetConn *n = g_new0(NetConn, 1);
    n->id = g_strdup(c->id);
    n->name = g_strdup(c->name);
    n->type = g_strdup(c->type);
    n->host = g_strdup(c->host);
    n->user = g_strdup(c->user);
    n->folder = g_strdup(c->folder);
    n->share = g_strdup(c->share);
    n->domain = g_strdup(c->domain);
    n->keyfile = g_strdup(c->keyfile);
    n->port = c->port;
    n->use_key = c->use_key;
    n->remember = c->remember;
    return n;
}

static char *get(GKeyFile *kf, const char *g, const char *k)
{
    char *v = g_key_file_get_string(kf, g, k, NULL);
    return v ? v : g_strdup("");
}

/* the saved connections, in the file's order (NetConn*, freed with the array) */
GPtrArray *net_conns(void)
{
    GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify) net_conn_free);
    GKeyFile *kf = servers_load();
    char **groups = g_key_file_get_groups(kf, NULL);
    for (int i = 0; groups[i]; i++) {
        if (strncmp(groups[i], "c-", 2))
            continue;                       /* [hidden] and such */
        NetConn *c = g_new0(NetConn, 1);
        c->id = g_strdup(groups[i]);
        c->name = get(kf, groups[i], "name");
        c->type = get(kf, groups[i], "type");
        c->host = get(kf, groups[i], "host");
        c->user = get(kf, groups[i], "user");
        c->folder = get(kf, groups[i], "folder");
        c->share = get(kf, groups[i], "share");
        c->domain = get(kf, groups[i], "domain");
        c->keyfile = get(kf, groups[i], "keyfile");
        c->port = g_key_file_get_integer(kf, groups[i], "port", NULL);
        c->use_key = g_key_file_get_boolean(kf, groups[i], "key", NULL);
        c->remember = g_key_file_get_boolean(kf, groups[i], "remember", NULL);
        if (strcmp(c->type, "smb") && strcmp(c->type, "rsh")) {
            g_free(c->type);
            c->type = g_strdup("sftp");
        }
        if (!*c->name) {
            g_free(c->name);
            c->name = g_strdup(c->host);
        }
        g_ptr_array_add(a, c);
    }
    g_strfreev(groups);
    g_key_file_free(kf);
    return a;
}

NetConn *net_conn_find(GPtrArray *a, const char *id)
{
    for (guint i = 0; a && id && i < a->len; i++)
        if (!strcmp(((NetConn *) a->pdata[i])->id, id))
            return a->pdata[i];
    return NULL;
}

/* one connection written (new: a fresh id), the others and [hidden] untouched */
gboolean net_conn_save(NetConn *c, GError **err)
{
    GKeyFile *kf = servers_load();
    if (!c->id || !*c->id) {
        g_free(c->id);
        do {
            guint32 r = g_random_int();
            c->id = g_strdup_printf("c-%08x", r);
        } while (g_key_file_has_group(kf, c->id));
    }
    const char *g = c->id;
    g_key_file_set_string(kf, g, "name", c->name ? c->name : "");
    g_key_file_set_string(kf, g, "type", c->type ? c->type : "sftp");
    g_key_file_set_string(kf, g, "host", c->host ? c->host : "");
    g_key_file_set_integer(kf, g, "port", c->port);
    g_key_file_set_string(kf, g, "user", c->user ? c->user : "");
    g_key_file_set_string(kf, g, "folder", c->folder ? c->folder : "");
    g_key_file_set_string(kf, g, "share", c->share ? c->share : "");
    g_key_file_set_string(kf, g, "domain", c->domain ? c->domain : "");
    g_key_file_set_boolean(kf, g, "key", c->use_key);
    g_key_file_set_string(kf, g, "keyfile", c->keyfile ? c->keyfile : "");
    g_key_file_set_boolean(kf, g, "remember", c->remember);
    gboolean ok = servers_save(kf, err);
    g_key_file_free(kf);
    return ok;
}

gboolean net_conn_delete(const char *id, GError **err)
{
    GKeyFile *kf = servers_load();
    g_key_file_remove_group(kf, id, NULL);
    gboolean ok = servers_save(kf, err);
    g_key_file_free(kf);
    return ok;
}

/* ---- addresses and where they are mounted ---------------------------------------------------- */
/* characters an address part may have (millerx-mount checks again, strictly) */
static gboolean plain(const char *s, const char *extra)
{
    if (!s || !*s || *s == '-')
        return FALSE;
    for (; *s; s++)
        if (!g_ascii_isalnum(*s) && !strchr(extra, *s))
            return FALSE;
    return TRUE;
}

/* the folder part, as it is called (millerx-mount takes the address plainly; a bookmark's %20 is
 * undone before it gets there) */
static void add_folder(GString *u, const char *folder)
{
    if (!folder || !*folder)
        return;
    if (*folder != '/')
        g_string_append_c(u, '/');
    g_string_append(u, folder);
}

/* sftp://user@host:port/folder, smb://user@host:port/share/folder, rsh://user@host/folder */
char *net_conn_url(const NetConn *c)
{
    GString *u = g_string_new(NULL);
    g_string_append_printf(u, "%s://", c->type);
    if (c->user && *c->user)
        g_string_append_printf(u, "%s@", c->user);
    g_string_append(u, c->host ? c->host : "");
    if (c->port > 0 && strcmp(c->type, "rsh"))
        g_string_append_printf(u, ":%d", c->port);
    if (!strcmp(c->type, "smb")) {
        g_string_append_c(u, '/');
        g_string_append(u, c->share ? c->share : "");
    }
    add_folder(u, c->folder);
    if (u->str[u->len - 1] != '/' && !(c->folder && *c->folder))
        g_string_append_c(u, '/');
    return g_string_free(u, FALSE);
}

gboolean net_is_url(const char *s)
{
    return s && (g_str_has_prefix(s, "sftp://") || g_str_has_prefix(s, "smb://") || g_str_has_prefix(s, "rsh://"));
}

/* $XDG_RUNTIME_DIR/millerx/net, where millerx-mount puts them; NULL without a runtime folder */
char *net_dir(void)
{
    const char *run = g_getenv("XDG_RUNTIME_DIR");
    return run && *run ? g_build_filename(run, "millerx", "net", NULL) : NULL;
}

/* the folder's name, as millerx-mount makes it: [rsh:][user@]host[:port], smb:HOST[:PORT]:SHARE */
static char *mount_name(const char *type, const char *user, const char *host, int port, const char *share)
{
    if (!strcmp(type, "smb")) {             /* the share's folder doesn't carry the user */
        return port && port != 445 ? g_strdup_printf("smb:%s:%d:%s", host, port, share)
                                   : g_strdup_printf("smb:%s:%s", host, share);
    }
    GString *s = g_string_new(!strcmp(type, "rsh") ? "rsh:" : "");
    if (user && *user)
        g_string_append_printf(s, "%s@", user);
    g_string_append(s, host);
    if (port && strcmp(type, "rsh"))
        g_string_append_printf(s, ":%d", port);
    return g_string_free(s, FALSE);
}

/* where a connection is mounted when it is connected (it may not be) */
char *net_conn_mount(const NetConn *c)
{
    char *dir = net_dir();
    if (!dir)
        return NULL;
    char *n = mount_name(c->type, c->user, c->host, c->port, c->share), *p = g_build_filename(dir, n, NULL);
    g_free(n);
    g_free(dir);
    return p;
}

/* is dir a mount right now? (the mount table: asking a dead server itself could hang) */
gboolean net_mounted(const char *dir)
{
    FILE *f = dir ? setmntent("/proc/self/mounts", "r") : NULL;
    gboolean yes = FALSE;
    struct mntent *e;
    while (f && !yes && (e = getmntent(f)))
        yes = !strcmp(e->mnt_dir, dir);
    if (f)
        endmntent(f);
    return yes;
}

/* path inside one of millerx-mount's mounts: that mount's folder (new), else NULL */
char *net_mount_root(const char *path)
{
    char *dir = path ? net_dir() : NULL;
    if (!dir)
        return NULL;
    size_t dl = strlen(dir);
    char *root = NULL;
    if (!strncmp(path, dir, dl) && path[dl] == '/' && path[dl + 1]) {
        const char *name = path + dl + 1, *slash = strchr(name, '/');
        root = g_strndup(path, slash ? (size_t) (slash - path) : strlen(path));
        if (!net_mounted(root))
            g_clear_pointer(&root, g_free);
    }
    g_free(dir);
    return root;
}

gboolean net_is_ours(const char *mount_dir)
{
    char *dir = net_dir();
    size_t dl = dir ? strlen(dir) : 0;
    gboolean r = dir && !strncmp(mount_dir, dir, dl) && mount_dir[dl] == '/';
    g_free(dir);
    return r;
}

/* the address a folder inside one of our mounts stands for: smb:nas:music/x → smb://nas/music/x;
 * NULL when path isn't on a server */
char *net_address(const char *path)
{
    char *root = net_mount_root(path);
    if (!root)
        return NULL;
    const char *name = strrchr(root, '/') + 1, *rest = path + strlen(root);
    char *url;
    if (!strncmp(name, "smb:", 4)) {                /* smb:HOST[:PORT]:SHARE */
        const char *last = strrchr(name, ':');
        url = g_strdup_printf("smb://%.*s/%s%s", (int) (last - name - 4), name + 4, last + 1, *rest ? rest : "/");
    } else if (!strncmp(name, "rsh:", 4)) {
        url = g_strdup_printf("rsh://%s%s", name + 4, *rest ? rest : "/");
    } else {
        url = g_strdup_printf("sftp://%s%s", name, *rest ? rest : "/");
    }
    g_free(root);
    return url;
}

/* the window title's name for a folder on a server: "folder — server", or the server alone */
char *net_title(const char *path)
{
    char *root = net_mount_root(path);
    if (!root)
        return NULL;
    char *base = g_path_get_basename(root), *server = base;
    if (!strncmp(base, "smb:", 4))                  /* smb:nas:music → music — nas */
        server = base + 4;
    else if (!strncmp(base, "rsh:", 4))
        server = base + 4;
    char *t;
    if (!strcmp(path, root) && !strncmp(base, "smb:", 4)) {
        const char *last = strrchr(server, ':');
        t = g_strdup_printf("%s — %.*s", last + 1, (int) (last - server), server);
    } else if (!strcmp(path, root)) {
        t = g_strdup(server);
    } else {
        char *b = g_path_get_basename(path), *d = g_filename_display_name(b);
        t = g_strdup_printf("%s — %s", d, server);
        g_free(d);
        g_free(b);
    }
    g_free(base);
    g_free(root);
    return t;
}

/* ---- ~/.ssh/config's servers, and the hidden ones --------------------------------------------- */
static const char *const GIT_HOSTS[] = {
    "github.com", "ssh.github.com", "gitlab.com", "altssh.gitlab.com", "codeberg.org", "bitbucket.org",
    "altssh.bitbucket.org", "git.sr.ht", "ssh.dev.azure.com", "vs-ssh.visualstudio.com", NULL
};

/* the Host lines of ~/.ssh/config (not patterns), each with its HostName: pairs name, where.
 * Only read, never written. */
GPtrArray *net_ssh_hosts(void)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    char *fn = g_build_filename(g_get_home_dir(), ".ssh", "config", NULL), *data = NULL;
    gboolean ok = g_file_get_contents(fn, &data, NULL, NULL);
    g_free(fn);
    if (!ok)
        return a;
    char **lines = g_strsplit(data, "\n", -1);
    g_free(data);
    guint first = 0;
    char *host = NULL;
    for (int i = 0;; i++) {
        char *line = lines[i] ? g_strstrip(lines[i]) : NULL;
        char *hash = line ? strchr(line, '#') : NULL;
        if (hash)
            *hash = 0;
        char key[32] = "", *val = line ? line : (char *) "";
        if (line) {
            size_t k = strcspn(line, " \t=");
            g_snprintf(key, sizeof key, "%.*s", (int) MIN(k, 31), line);
            val = line + k;
            while (*val == ' ' || *val == '\t' || *val == '=')
                val++;
            g_strchomp(val);
        }
        if (!line || !g_ascii_strcasecmp(key, "Host") || !g_ascii_strcasecmp(key, "Match")) {
            for (guint j = first; j < a->len; j += 2)       /* the block before is complete */
                if (host) {
                    g_free(a->pdata[j + 1]);
                    a->pdata[j + 1] = g_strdup(host);
                }
            g_clear_pointer(&host, g_free);
            first = a->len;
            if (!line)
                break;
            if (g_ascii_strcasecmp(key, "Host"))
                continue;
            char **w = g_strsplit_set(val, " \t", -1);       /* one row per server: its first name */
            for (int k = 0; w[k]; k++)
                if (*w[k] && !strpbrk(w[k], "*?!") && plain(w[k], ".-_")) {
                    g_ptr_array_add(a, g_strdup(w[k]));
                    g_ptr_array_add(a, g_strdup(w[k]));
                    break;
                }
            g_strfreev(w);
        } else if (!g_ascii_strcasecmp(key, "HostName")) {
            g_free(host);
            host = g_strdup(val);
        }
    }
    g_strfreev(lines);
    return a;
}

static gboolean git_host(const char *name, const char *where)
{
    for (int i = 0; GIT_HOSTS[i]; i++)
        if (!g_ascii_strcasecmp(name, GIT_HOSTS[i]) || (where && !g_ascii_strcasecmp(where, GIT_HOSTS[i])))
            return TRUE;
    return FALSE;
}

/* hidden: what you said ([hidden] hide / show), else the git hosts */
gboolean net_host_hidden(const char *name, const char *where)
{
    GKeyFile *kf = servers_load();
    char **hide = g_key_file_get_string_list(kf, "hidden", "hide", NULL, NULL);
    char **show = g_key_file_get_string_list(kf, "hidden", "show", NULL, NULL);
    g_key_file_free(kf);
    gboolean r = hide && g_strv_contains((const char *const *) hide, name) ? TRUE
               : show && g_strv_contains((const char *const *) show, name) ? FALSE
               : git_host(name, where);
    g_strfreev(hide);
    g_strfreev(show);
    return r;
}

static char **strv_without(char **v, const char *s)
{
    GPtrArray *a = g_ptr_array_new();
    for (int i = 0; v && v[i]; i++)
        if (strcmp(v[i], s))
            g_ptr_array_add(a, g_strdup(v[i]));
    g_ptr_array_add(a, NULL);
    g_strfreev(v);
    return (char **) g_ptr_array_free(a, FALSE);
}

void net_host_set_hidden(const char *name, gboolean hide)
{
    GKeyFile *kf = servers_load();
    char **h = strv_without(g_key_file_get_string_list(kf, "hidden", "hide", NULL, NULL), name);
    char **s = strv_without(g_key_file_get_string_list(kf, "hidden", "show", NULL, NULL), name);
    GPtrArray *add = g_ptr_array_new();
    char **target = hide ? h : s;
    for (int i = 0; target[i]; i++)
        g_ptr_array_add(add, target[i]);
    g_ptr_array_add(add, (gpointer) name);
    g_key_file_set_string_list(kf, "hidden", hide ? "hide" : "show", (const char *const *) add->pdata, add->len);
    g_key_file_set_string_list(kf, "hidden", hide ? "show" : "hide", (const char *const *) (hide ? s : h),
                               g_strv_length(hide ? s : h));
    g_ptr_array_free(add, TRUE);
    servers_save(kf, NULL);
    g_strfreev(h);
    g_strfreev(s);
    g_key_file_free(kf);
}

/* ---- millerx-mount ------------------------------------------------------------------------------ */
/* next to our own program first (a build folder), else the installed one */
static char *helper_path(const char *name)
{
    char *self = g_file_read_link("/proc/self/exe", NULL);
    if (self) {
        char *dir = g_path_get_dirname(self), *p = g_build_filename(dir, name, NULL);
        g_free(dir);
        g_free(self);
        if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE))
            return p;
        g_free(p);
    }
    char *inst = g_build_filename(MILLERX_BINDIR, name, NULL);
    if (g_file_test(inst, G_FILE_TEST_IS_EXECUTABLE))
        return inst;
    g_free(inst);
    return NULL;
}

enum { NM_OK = 0, NM_FAILED = 1, NM_BAD = 2, NM_MISSING = 3, NM_REJECTED = 4, NM_CANCELLED = 5 };

typedef struct {
    Win *w;
    NetConn *conn;              /* the saved connection, or NULL for a typed address */
    char *url;
    char *secret;               /* what went to millerx-mount, wiped after */
    char *pending;              /* typed here and to be remembered: stored once it worked */
    gboolean remember;          /* store it when it worked */
    NetDone done;
    gpointer data;
    GDestroyNotify data_free;   /* data's, when the Mount goes (done or not) */
} Mount;

static void mount_free(Mount *m)
{
    win_unref(m->w);
    net_conn_free(m->conn);
    g_free(m->url);
    netpw_wipe(m->secret);
    netpw_wipe(m->pending);
    if (m->data_free && m->data)
        m->data_free(m->data);
    g_free(m);
}

static void run_mount(Mount *m);

/* the password (or a key's passphrase) for a connection, asked here: OK, and what was typed */
char *net_ask_secret(GtkWindow *parent, const char *title, const char *text, const char *why, gboolean *remember,
                     gboolean offer_remember)
{
    GtkWidget *d = gtk_dialog_new_with_buttons(title, parent, GTK_DIALOG_MODAL, _("Cancel"), GTK_RESPONSE_CANCEL,
                                               _("Connect"), GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    g_object_set(box, "margin", 12, "spacing", 8, NULL);
    if (why) {
        GtkWidget *w = gtk_label_new(why);
        gtk_label_set_xalign(GTK_LABEL(w), 0);
        gtk_style_context_add_class(gtk_widget_get_style_context(w), "error");
        gtk_box_pack_start(GTK_BOX(box), w, FALSE, FALSE, 0);
    }
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 50);
    gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
    GtkWidget *e = net_secret_entry();
    gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
    GtkWidget *cb = NULL;
    if (offer_remember) {
        cb = gtk_check_button_new_with_label(_("Remember it (in millerX's password file, behind the master password)"));
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), remember && *remember);
        gtk_box_pack_start(GTK_BOX(box), cb, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(d);
    gtk_widget_grab_focus(e);
    char *res = NULL;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        res = g_strdup(gtk_entry_get_text(GTK_ENTRY(e)));
        if (remember)
            *remember = cb && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(cb));
    }
    gtk_entry_set_text(GTK_ENTRY(e), "");
    gtk_widget_destroy(d);
    return res;
}

/* a password field with an eye that shows what was typed */
static void eye_clicked(GtkEntry *e, GtkEntryIconPosition pos, GdkEvent *ev, gpointer d)
{
    gboolean vis = !gtk_entry_get_visibility(e);
    gtk_entry_set_visibility(e, vis);
    gtk_entry_set_icon_from_icon_name(e, GTK_ENTRY_ICON_SECONDARY, vis ? "view-conceal-symbolic" : "view-reveal-symbolic");
}

GtkWidget *net_secret_entry(void)
{
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
    gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(e), 30);
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(e), GTK_ENTRY_ICON_SECONDARY, "view-reveal-symbolic");
    gtk_entry_set_icon_tooltip_text(GTK_ENTRY(e), GTK_ENTRY_ICON_SECONDARY, _("Show or hide it"));
    g_signal_connect(e, "icon-press", G_CALLBACK(eye_clicked), NULL);
    return e;
}

static char *conn_who(const NetConn *c)
{
    if (!strcmp(c->type, "smb"))
        return g_strdup_printf("%s@%s/%s", *c->user ? c->user : g_get_user_name(), c->host, c->share);
    return *c->user ? g_strdup_printf("%s@%s", c->user, c->host) : g_strdup(c->host);
}

static void mount_finished(GObject *src, GAsyncResult *res, gpointer data)
{
    Mount *m = data;
    char *out = NULL, *err = NULL;
    GError *e = NULL;
    GSubprocess *p = G_SUBPROCESS(src);
    gboolean ran = g_subprocess_communicate_utf8_finish(p, res, &out, &err, &e);
    int code = ran && g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : NM_FAILED;
    netpw_wipe(m->secret);
    m->secret = NULL;
    Win *w = m->w;
    if (!w->dead)
        win_status(w, " ");
    if (code == NM_OK && out && *out) {
        g_strchomp(out);
        if (m->conn && m->remember && m->conn->id && m->pending)
            netpw_set(w->dead ? NULL : GTK_WINDOW(w->window), m->conn->id, m->pending);
        computer_refresh_all();
        if (m->done && !w->dead)
            m->done(w, out, m->data);
        else if (!w->dead)
            net_show(w, out);
    } else if (code == NM_REJECTED && m->conn && !w->dead) {
        /* the stored (or just typed) one wasn't accepted: ask, and try again */
        char *who = conn_who(m->conn), *t = g_strdup_printf(m->conn->use_key ? _("The passphrase of the key %s:")
                                                                             : _("The password for %s:"),
                                                           m->conn->use_key ? m->conn->keyfile : who);
        gboolean rem = m->conn->remember;
        char *s = net_ask_secret(GTK_WINDOW(w->window), m->conn->name, t,
                                 m->conn->use_key ? _("That passphrase wasn't accepted.") : _("That password wasn't accepted."),
                                 &rem, TRUE);
        g_free(t);
        g_free(who);
        if (s) {
            Mount *again = g_new0(Mount, 1);
            again->w = win_ref(w);
            again->conn = net_conn_copy(m->conn);
            again->url = g_strdup(m->url);
            again->secret = g_strdup(s);
            again->pending = s;
            again->remember = rem;
            again->done = m->done;
            again->data = m->data;
            again->data_free = m->data_free;
            m->done = NULL;
            m->data = NULL;                 /* the new try has it now */
            run_mount(again);
        } else {
            win_status(w, _("Not connected."));
        }
    } else if (code == NM_CANCELLED) {
        if (!w->dead)
            win_status(w, _("Not connected."));
    } else if (!w->dead) {
        char *msg = err && *err ? g_strstrip(g_strdup(err)) : g_strdup(e ? e->message : _("It couldn't be connected."));
        char *t = g_strdup_printf(_("Couldn't connect to %s"), m->conn ? m->conn->name : m->url);
        win_error(w, t, msg);
        g_free(t);
        g_free(msg);
    }
    if (out)
        memset(out, 0, strlen(out));
    g_free(out);
    g_free(err);
    g_clear_error(&e);
    netpw_wipe(m->pending);
    m->pending = NULL;
    mount_free(m);
}

static void run_mount(Mount *m)
{
    char *helper = helper_path("millerx-mount");
    if (!helper) {
        win_error(m->w, _("Network places need millerx-mount"),
                  _("It comes with millerX; this installation doesn't have it. Reinstall millerX."));
        mount_free(m);
        return;
    }
    GPtrArray *argv = g_ptr_array_new();
    g_ptr_array_add(argv, helper);
    if (m->secret) {
        g_ptr_array_add(argv, "--password-stdin");
        if (m->conn && m->conn->use_key)
            g_ptr_array_add(argv, "--secret-is-passphrase");
    }
    if (m->conn && m->conn->use_key && m->conn->keyfile && *m->conn->keyfile && !strcmp(m->conn->type, "sftp")) {
        g_ptr_array_add(argv, "--identity");
        g_ptr_array_add(argv, m->conn->keyfile);
    }
    if (m->conn && !strcmp(m->conn->type, "smb") && m->conn->domain && *m->conn->domain) {
        g_ptr_array_add(argv, "--domain");
        g_ptr_array_add(argv, m->conn->domain);
    }
    g_ptr_array_add(argv, m->url);      /* an address starts with its scheme: never taken for an option */
    g_ptr_array_add(argv, NULL);
    GError *e = NULL;
    GSubprocess *p = g_subprocess_newv((const char *const *) argv->pdata,
                                       G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                       G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
    g_ptr_array_free(argv, TRUE);       /* the array only; the strings are ours or the connection's */
    g_free(helper);
    if (!p) {
        win_error(m->w, _("Couldn't start millerx-mount"), e->message);
        g_error_free(e);
        mount_free(m);
        return;
    }
    if (!m->w->dead)
        win_status(m->w, _("Connecting to %s …"), m->conn ? m->conn->name : m->url);
    char *in = m->secret ? g_strconcat(m->secret, "\n", NULL) : NULL;
    g_subprocess_communicate_utf8_async(p, in ? in : "", NULL, mount_finished, m);
    netpw_wipe(in);
    g_object_unref(p);
}

/* ---- connecting ---------------------------------------------------------------------------------- */
/* a connection: its password from the file (or asked here), then millerx-mount */
void net_connect(Win *w, const NetConn *c, NetDone done, gpointer data)
{
    net_connect_given(w, c, NULL, done, data);
}

static void connect_full(Win *w, const NetConn *c, const char *given, NetDone done, gpointer data,
                         GDestroyNotify data_free);

/* … or with a password typed just now (the connection's page: Test, Connect before saving) */
void net_connect_given(Win *w, const NetConn *c, const char *given, NetDone done, gpointer data)
{
    connect_full(w, c, given, done, data, NULL);
}

static void connect_full(Win *w, const NetConn *c, const char *given, NetDone done, gpointer data,
                         GDestroyNotify data_free)
{
    if (w->dead) {                          /* its window closed meanwhile (a Settings page outlives it) */
        if (data_free && data)
            data_free(data);
        return;
    }
    Mount *m = g_new0(Mount, 1);
    m->data_free = data_free;
    m->w = win_ref(w);
    m->conn = net_conn_copy(c);
    m->url = net_conn_url(c);
    m->done = done;
    m->data = data;
    m->remember = c->remember;
    gboolean wants = !strcmp(c->type, "smb") || (!strcmp(c->type, "sftp") && !c->use_key);
    char *mp = net_conn_mount(c);
    gboolean already = mp && net_mounted(mp);
    g_free(mp);
    if (!already && given && *given && strcmp(c->type, "rsh")) {
        m->secret = g_strdup(given);
    } else if (!already && !strcmp(c->type, "rsh")) {
        /* rsh asks nothing */
    } else if (!already && c->remember && (wants || c->use_key) && netpw_exists()) {
        m->secret = netpw_get(GTK_WINDOW(w->window), c->id);  /* asks the master password once */
    }
    /* nothing stored (yet, or any more): asked here, so it can be remembered. A key is only asked
     * for when it is meant to be remembered; else ssh asks, if the key has a passphrase at all */
    if (!already && !m->secret && (wants || (c->use_key && c->remember))) {
        char *who = conn_who(c), *t = c->use_key ? g_strdup_printf(_("The passphrase of the key %s:"),
                                                                   *c->keyfile ? c->keyfile : _("(ssh's own)"))
                                                 : g_strdup_printf(_("The password for %s:"), who);
        gboolean rem = c->remember;
        char *s = net_ask_secret(GTK_WINDOW(w->window), c->name, t, NULL, &rem, TRUE);
        g_free(t);
        g_free(who);
        if (!s) {
            win_status(w, _("Not connected."));
            mount_free(m);
            return;
        }
        m->secret = s;
        m->remember = rem;
        if (rem)
            m->pending = g_strdup(s);
    }
    run_mount(m);
}

/* the saved connection an address belongs to: same type, host, user (none given: any) and port */
static NetConn *conn_for_url(GPtrArray *a, const char *url)
{
    char *scheme = g_uri_parse_scheme(url);
    const char *rest = strstr(url, "://");
    if (!scheme || !rest) {
        g_free(scheme);
        return NULL;
    }
    rest += 3;
    const char *slash = strchr(rest, '/');
    char *auth = g_strndup(rest, slash ? (gsize) (slash - rest) : strlen(rest));
    char *at = strrchr(auth, '@'), *hp = at ? at + 1 : auth, *user = at ? (*at = 0, auth) : NULL;
    char *colon = hp[0] == '[' ? strchr(hp, ']') : hp;
    colon = colon ? strrchr(colon, ':') : NULL;
    int port = colon ? atoi(colon + 1) : 0;
    if (colon)
        *colon = 0;
    char *share = NULL;
    if (!strcmp(scheme, "smb") && slash) {
        const char *s = slash + 1, *e = strchr(s, '/');
        share = g_strndup(s, e ? (gsize) (e - s) : strlen(s));
    }
    NetConn *found = NULL;
    for (guint i = 0; a && i < a->len && !found; i++) {
        NetConn *c = a->pdata[i];
        if (strcmp(c->type, scheme) || g_ascii_strcasecmp(c->host, hp) || (c->port ? c->port : 0) != port)
            continue;
        if (user && *user && strcmp(c->user, user))
            continue;
        if (share && g_strcmp0(c->share, share))
            continue;
        found = c;
    }
    g_free(share);
    g_free(auth);
    g_free(scheme);
    return found;
}

/* an address typed or bookmarked: through its saved connection if there is one (its password),
 * else straight to millerx-mount (ssh keys, or ssh asks) */
void net_open_url(Win *w, const char *url0, NetDone done, gpointer data)
{
    /* bookmarks are %-written (GTK's file): plain, as millerx-mount and the location bar have them */
    char *url = strchr(url0, '%') ? g_uri_unescape_string(url0, NULL) : NULL;
    if (!url || strpbrk(url, "\n\r"))
        url = (g_free(url), g_strdup(url0));
    GPtrArray *a = net_conns();
    NetConn *c = conn_for_url(a, url);
    if (c) {
        NetConn *cc = net_conn_copy(c);
        g_free(cc->folder);                     /* the address's own folder, not the saved one */
        const char *rest = strstr(url, "://") + 3, *slash = strchr(rest, '/');
        if (!strcmp(cc->type, "smb") && slash)
            slash = strchr(slash + 1, '/');
        cc->folder = g_strdup(slash ? slash : "");
        net_connect(w, cc, done, data);
        net_conn_free(cc);
    } else {
        Mount *m = g_new0(Mount, 1);
        m->w = win_ref(w);
        m->url = g_strdup(url);
        m->done = done;
        m->data = data;
        run_mount(m);
    }
    g_ptr_array_unref(a);
    g_free(url);
}

/* a connected folder shown: its row in the Computer column when it is the server's top, else the folder */
void net_show(Win *w, const char *folder)
{
    if (w->dead)
        return;
    GFile *f = g_file_new_for_path(folder);
    char *root = net_mount_root(folder);
    gboolean top = root && !strcmp(root, folder);
    if (!(top && computer_select_path(w, folder)))
        win_open_path(w, f);
    g_free(root);
    g_object_unref(f);
}

static void unmount_done(GObject *src, GAsyncResult *res, gpointer data)
{
    Win *w = data;
    char *err = NULL;
    GSubprocess *p = G_SUBPROCESS(src);
    gboolean ran = g_subprocess_communicate_utf8_finish(p, res, NULL, &err, NULL);
    if (!w->dead) {
        if (ran && g_subprocess_get_if_exited(p) && g_subprocess_get_exit_status(p) == 0) {
            win_status(w, _("Disconnected."));
        } else {
            char *m = err && *err ? g_strstrip(g_strdup(err)) : g_strdup(_("It couldn't be let go of."));
            win_error(w, _("Couldn't disconnect"), m);
            g_free(m);
        }
    }
    computer_refresh_all();
    g_free(err);
    win_unref(w);
}

/* let go of a server; windows inside it step out first, so nothing of ours keeps it busy */
void net_disconnect(Win *w, const char *mount_dir)
{
    char *helper = helper_path("millerx-mount");
    if (!helper)
        return;
    net_leave_everywhere(mount_dir);
    const char *argv[] = { helper, "--unmount", mount_dir, NULL };
    GError *e = NULL;
    GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
    g_free(helper);
    if (!p) {
        win_error(w, _("Couldn't start millerx-mount"), e->message);
        g_error_free(e);
        return;
    }
    win_status(w, _("Disconnecting …"));
    g_subprocess_communicate_utf8_async(p, NULL, NULL, unmount_done, win_ref(w));
    g_object_unref(p);
}

/* "Test" in the connection's page: connect, and let go again if it wasn't connected before */
typedef struct {
    gboolean was;
    GtkWindow *parent;          /* weak: the page may be closed before the answer comes */
} Test;

static void test_free(gpointer data)
{
    Test *t = data;
    if (t->parent)
        g_object_remove_weak_pointer(G_OBJECT(t->parent), (gpointer *) &t->parent);
    g_free(t);
}

static void test_done(Win *w, const char *folder, gpointer data)
{
    Test *t = data;
    char *root = net_mount_root(folder), *addr = net_address(folder);
    if (!t->was && root)
        net_disconnect(w, root);
    GtkWidget *d = gtk_message_dialog_new(t->parent ? t->parent : w->dead ? NULL : GTK_WINDOW(w->window),
                                          GTK_DIALOG_MODAL, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "%s", _("It works."));
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), _("Connected to %s."), addr ? addr : folder);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    g_free(addr);
    g_free(root);
}

void net_test(Win *w, const NetConn *c, const char *given, GtkWindow *parent)
{
    Test *t = g_new0(Test, 1);
    char *mp = net_conn_mount(c);
    t->was = mp && net_mounted(mp);
    t->parent = parent;
    if (parent)
        g_object_add_weak_pointer(G_OBJECT(parent), (gpointer *) &t->parent);
    g_free(mp);
    connect_full(w, c, given, test_done, t, test_free);
}

/* ---- millerx --askpass: what ssh asks besides, as a window ------------------------------------- */
/* millerx --askpass question|secret TITLE TEXT: the answer on stdout, exit 0; 1 when cancelled */
int net_askpass_main(int argc, char **argv)
{
    if (argc < 5)
        return 2;
    gtk_init(NULL, NULL);
    gboolean question = !strcmp(argv[2], "question");
    GtkWidget *d = gtk_dialog_new_with_buttons(argv[3], NULL, GTK_DIALOG_MODAL, _("Cancel"), GTK_RESPONSE_CANCEL,
                                               _("Connect"), GTK_RESPONSE_OK, NULL);
    gtk_window_set_icon_name(GTK_WINDOW(d), "millerx");
    gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
    gtk_window_set_keep_above(GTK_WINDOW(d), TRUE);
    gtk_dialog_set_default_response(GTK_DIALOG(d), question ? GTK_RESPONSE_CANCEL : GTK_RESPONSE_OK);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    g_object_set(box, "margin", 12, "spacing", 8, NULL);
    GtkWidget *l = gtk_label_new(argv[4]);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 60);
    gtk_label_set_selectable(GTK_LABEL(l), TRUE);     /* a fingerprint to copy and compare */
    gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
    GtkWidget *e = question ? NULL : net_secret_entry();
    if (e)
        gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
    gtk_widget_show_all(d);
    if (e)
        gtk_widget_grab_focus(e);
    int r = gtk_dialog_run(GTK_DIALOG(d));
    if (r == GTK_RESPONSE_OK) {
        if (question) {
            fputs("yes\n", stdout);
        } else {
            const char *s = gtk_entry_get_text(GTK_ENTRY(e));
            fputs(s, stdout);
            fputc('\n', stdout);
            gtk_entry_set_text(GTK_ENTRY(e), "");
        }
        fflush(stdout);
    }
    gtk_widget_destroy(d);
    return r == GTK_RESPONSE_OK ? 0 : 1;
}

/* ---- the Computer column's network rows ------------------------------------------------------- */
/* a row's object: what it is (connection id, ssh host or a mount of its own) and its address */
static GObject *row_obj(const char *id, const char *host, const char *url, const char *mount)
{
    GObject *o = g_object_new(G_TYPE_OBJECT, NULL);
    g_object_set_data_full(o, "net-id", g_strdup(id), g_free);
    g_object_set_data_full(o, "net-host", g_strdup(host), g_free);
    g_object_set_data_full(o, "net-url", g_strdup(url), g_free);
    g_object_set_data_full(o, "net-mount", g_strdup(mount), g_free);
    return o;
}

void net_fill_computer(Column *c, NetRowFn add)
{
    GHashTable *shown = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);   /* mount folders */
    GPtrArray *a = net_conns();
    for (guint i = 0; i < a->len; i++) {
        NetConn *n = a->pdata[i];
        char *mp = net_conn_mount(n), *url = net_conn_url(n);
        gboolean on = mp && net_mounted(mp);
        GObject *o = row_obj(n->id, NULL, url, mp);
        char *info = g_strdup_printf("%s\n%s\n%s", on ? mp : "", url, n->type);
        add(c, n->name, on ? mp : NULL, o, info);
        if (mp)
            g_hash_table_add(shown, g_strdup(mp));
        g_free(info);
        g_object_unref(o);
        g_free(url);
        g_free(mp);
    }
    GPtrArray *h = net_ssh_hosts();
    for (guint i = 0; i + 1 < h->len; i += 2) {
        const char *name = h->pdata[i], *where = h->pdata[i + 1];
        if (net_host_hidden(name, where))
            continue;
        NetConn tmp = { .type = "sftp", .host = (char *) name, .user = "", .share = "" };
        char *mp = net_conn_mount(&tmp), *url = g_strdup_printf("sftp://%s/", name);
        if (mp && g_hash_table_contains(shown, mp)) {       /* a saved connection says it already */
            g_free(mp);
            g_free(url);
            continue;
        }
        gboolean on = mp && net_mounted(mp);
        GObject *o = row_obj(NULL, name, url, mp);
        char *info = g_strdup_printf("%s\n%s\nsftp", on ? mp : "", url);
        add(c, name, on ? mp : NULL, o, info);
        if (mp)
            g_hash_table_add(shown, g_strdup(mp));
        g_free(info);
        g_object_unref(o);
        g_free(url);
        g_free(mp);
    }
    g_ptr_array_unref(h);
    /* what else millerx-mount has connected (an address typed, a bookmark) */
    char *dir = net_dir();
    FILE *f = dir ? setmntent("/proc/self/mounts", "r") : NULL;
    struct mntent *e;
    size_t dl = dir ? strlen(dir) : 0;
    while (f && (e = getmntent(f))) {
        if (strncmp(e->mnt_dir, dir, dl) || e->mnt_dir[dl] != '/' || g_hash_table_contains(shown, e->mnt_dir))
            continue;
        g_hash_table_add(shown, g_strdup(e->mnt_dir));
        char *url = net_address(e->mnt_dir), *title = net_title(e->mnt_dir);
        GObject *o = row_obj(NULL, NULL, url, e->mnt_dir);
        char *info = g_strdup_printf("%s\n%s\n%s", e->mnt_dir, url ? url : "", e->mnt_type);
        add(c, title ? title : e->mnt_dir, e->mnt_dir, o, info);
        g_free(info);
        g_object_unref(o);
        g_free(title);
        g_free(url);
    }
    if (f)
        endmntent(f);
    g_free(dir);
    g_ptr_array_unref(a);
    g_hash_table_unref(shown);
}

/* a click on a network row that isn't connected yet */
void net_row_activate(Win *w, GObject *o)
{
    const char *id = g_object_get_data(o, "net-id"), *url = g_object_get_data(o, "net-url");
    if (id) {
        GPtrArray *a = net_conns();
        NetConn *c = net_conn_find(a, id);
        if (c)
            net_connect(w, c, NULL, NULL);
        g_ptr_array_unref(a);
    } else if (url) {
        net_open_url(w, url, NULL, NULL);
    }
}

/* how a place is shown in the status line and the preview: on a server its address
 * (sftp://biz/var), else its path */
char *net_shown_path(GFile *f)
{
    char *t = trash_shown(f);           /* in the trash: trash:///name, not …/Trash/files/name */
    if (t)
        return t;
    char *p = file_path(f), *a = net_address(p);
    if (a) {
        g_free(p);
        return a;
    }
    return p;
}
