/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* Settings → Network (Mi, 2026-11-29): your connections, each with its own page (name, server, port,
 * user, password, and what else its kind needs), the passwords' master password, and which of
 * ~/.ssh/config's servers show in the Computer column. Also the "Connect to server…" window. */
#include "millerx.h"
#include <string.h>
#include <errno.h>
#include <stdlib.h>

typedef struct {
    Win *w;
    GtkWidget *list, *pw_state, *pw_change, *pw_forget, *hosts;
} NetSet;

static GList *OPEN;                 /* the open Network pages, all refreshed after a change */

static void fill(NetSet *n);

static void refresh_all(void)
{
    for (GList *l = OPEN; l; l = l->next)
        fill(l->data);
    computer_refresh_all();
}

static GtkWindow *top_of(GtkWidget *w)
{
    GtkWidget *t = gtk_widget_get_toplevel(w);
    return GTK_IS_WINDOW(t) ? GTK_WINDOW(t) : NULL;
}

static void error_box(GtkWindow *parent, const char *title, const char *text)
{
    GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static gboolean confirm(GtkWindow *parent, const char *title, const char *text, const char *ok)
{
    GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text);
    gtk_dialog_add_button(GTK_DIALOG(d), _("Cancel"), GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(d), ok, GTK_RESPONSE_OK);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
    int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    return r == GTK_RESPONSE_OK;
}

/* ---- one connection's page ---------------------------------------------------------------------- */
enum { R_TEST = 1, R_CONNECT, R_DELETE };

typedef struct {
    NetConn *orig;                  /* as saved (NULL: a new one) */
    GtkWidget *d, *name, *type, *host, *port, *user, *login_pw, *login_key, *keyfile, *keyclear, *secret,
              *secret_l, *remember, *share, *domain, *folder, *rsh_note, *why;
    GtkWidget *rows_sftp[4], *rows_smb[4];      /* label + field of what only that kind has */
    gboolean stored;                /* a password is kept for it (it was remembered when opened) */
} Page;

static GtkWidget *label(const char *t)
{
    GtkWidget *l = gtk_label_new(t);
    gtk_label_set_xalign(GTK_LABEL(l), 1);
    return l;
}

static void row(GtkWidget *grid, int *r, const char *t, GtkWidget *w, GtkWidget **keep)
{
    GtkWidget *l = label(t);
    gtk_grid_attach(GTK_GRID(grid), l, 0, *r, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), w, 1, *r, 1, 1);
    gtk_widget_set_hexpand(w, TRUE);
    if (keep) {
        keep[0] = l;
        keep[1] = w;
    }
    (*r)++;
}

static const char *type_of(Page *p)
{
    const char *t = gtk_combo_box_get_active_id(GTK_COMBO_BOX(p->type));
    return t ? t : "sftp";
}

/* what the kind and the login need, shown; the rest hidden */
static void page_update(GtkWidget *any, Page *p)
{
    const char *t = type_of(p);
    gboolean sftp = !strcmp(t, "sftp"), smb = !strcmp(t, "smb"), rsh = !strcmp(t, "rsh");
    for (int i = 0; i < 4; i++) {
        if (p->rows_sftp[i])
            gtk_widget_set_visible(p->rows_sftp[i], sftp);
        if (p->rows_smb[i])
            gtk_widget_set_visible(p->rows_smb[i], smb);
    }
    gboolean key = sftp && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->login_key));
    gtk_widget_set_sensitive(p->keyfile, key);
    gtk_widget_set_sensitive(p->keyclear, key);
    gtk_widget_set_visible(p->secret_l, !rsh);
    gtk_widget_set_visible(p->secret, !rsh);
    gtk_widget_set_visible(p->remember, !rsh);
    gtk_widget_set_visible(p->rsh_note, rsh);
    gtk_widget_set_sensitive(p->port, !rsh);
    gtk_label_set_text(GTK_LABEL(p->secret_l), key ? _("Key passphrase") : _("Password"));
    char *ph = g_strdup_printf(_("%d (the usual)"), sftp ? 22 : smb ? 445 : 514);
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->port), ph);
    g_free(ph);
    if (p->stored)
        gtk_entry_set_placeholder_text(GTK_ENTRY(p->secret), _("stored (the eye shows it)"));
    else
        gtk_entry_set_placeholder_text(GTK_ENTRY(p->secret), key ? _("none, or ask when connecting")
                                                                 : _("asked when connecting, if empty"));
}

/* the eye: shows what is typed; on a stored one that wasn't loaded, it is fetched first (the master
 * password, once) */
static void secret_eye(GtkEntry *e, GtkEntryIconPosition pos, GdkEvent *ev, Page *p)
{
    /* runs after the eye's own handler (which flipped it already): empty and stored, fetch and show */
    if (p->stored && p->orig && !*gtk_entry_get_text(e)) {
        char *s = netpw_get(GTK_WINDOW(p->d), p->orig->id);
        if (s) {
            gtk_entry_set_text(e, s);
            netpw_wipe(s);
            gtk_entry_set_visibility(e, TRUE);
            gtk_entry_set_icon_from_icon_name(e, GTK_ENTRY_ICON_SECONDARY, "view-conceal-symbolic");
        }
    }
}

/* the page's fields as a connection (not saved); NULL with why when something isn't right */
static NetConn *page_read(Page *p, char **why)
{
    NetConn *c = g_new0(NetConn, 1);
    c->id = g_strdup(p->orig ? p->orig->id : "");
    c->type = g_strdup(type_of(p));
    c->host = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(p->host))));
    c->name = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(p->name))));
    c->user = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(p->user))));
    c->folder = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(p->folder))));
    c->share = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(p->share))));
    c->domain = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(p->domain))));
    c->keyfile = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(p->keyfile));
    if (!c->keyfile)
        c->keyfile = g_strdup("");
    const char *ps = gtk_entry_get_text(GTK_ENTRY(p->port));
    c->port = *ps && strspn(ps, "0123456789") == strlen(ps) && strlen(ps) <= 5 ? atoi(ps) : *ps ? -1 : 0;
    c->use_key = !strcmp(c->type, "sftp") && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->login_key));
    c->remember = strcmp(c->type, "rsh") && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->remember));
    if (!strcmp(c->type, "rsh"))
        c->port = 0;
    if (!*c->name) {
        g_free(c->name);
        c->name = g_strdup(c->host);
    }
    static const char *ok_host = ".-_:[]", *ok_user = "._-";
    *why = NULL;
    const char *bad = NULL;
    if (c->port < 0 || c->port > 65535)
        bad = _("The port is a number from 1 to 65535 (empty: the usual one).");
    else if (!*c->host)
        bad = _("The server's address is missing.");
    for (const char *s = c->host; !bad && *s; s++)
        if (!g_ascii_isalnum(*s) && !strchr(ok_host, *s))
            bad = _("The server's address has characters an address can't have.");
    if (!bad && (*c->host == '-' || *c->host == '.'))
        bad = _("The server's address has characters an address can't have.");
    for (const char *s = c->user; !bad && *s; s++)
        if (!g_ascii_isalnum(*s) && !strchr(ok_user, *s))
            bad = _("The user name has characters an address can't have.");
    if (!bad && *c->user == '-')
        bad = _("The user name has characters an address can't have.");
    if (!bad && !strcmp(c->type, "smb") && !*c->share)
        bad = _("An smb connection needs the share's name.");
    for (const char *s = c->share; !bad && !strcmp(c->type, "smb") && *s; s++)
        if (!g_ascii_isalnum(*s) && !strchr("._-$ ", *s))
            bad = _("The share's name has characters an smb address can't have.");
    for (const char *s = c->domain; !bad && !strcmp(c->type, "smb") && *s; s++)
        if (!g_ascii_isalnum(*s) && !strchr("._-", *s))
            bad = _("The domain has characters it can't have.");
    if (!bad && strpbrk(c->folder, "\n\r"))
        bad = _("A folder name with a line break can't be reached.");
    if (!bad && c->use_key && *c->keyfile && (c->keyfile[0] != '/' || strpbrk(c->keyfile, ",\n\r")))
        bad = _("The key file's path can't have a comma or a line break in it.");
    if (bad) {
        *why = g_strdup(bad);
        net_conn_free(c);
        return NULL;
    }
    return c;
}

static void keyfile_clear(GtkButton *b, Page *p)
{
    gtk_file_chooser_unselect_all(GTK_FILE_CHOOSER(p->keyfile));
}

/* the page itself; TRUE when something was saved or deleted */
static gboolean edit(NetSet *n, GtkWindow *parent, const NetConn *orig)
{
    Page *p = g_new0(Page, 1);
    p->orig = orig ? net_conn_copy(orig) : NULL;
    p->stored = orig && orig->remember && netpw_exists();
    p->d = gtk_dialog_new_with_buttons(orig ? orig->name : _("New connection"), parent, GTK_DIALOG_MODAL, NULL, NULL);
    GtkDialog *d = GTK_DIALOG(p->d);
    if (orig)
        gtk_dialog_add_button(d, _("Delete"), R_DELETE);
    gtk_dialog_add_button(d, _("Test"), R_TEST);
    gtk_dialog_add_button(d, _("Connect"), R_CONNECT);
    gtk_dialog_add_button(d, _("Cancel"), GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(d, _("Save"), GTK_RESPONSE_OK);
    gtk_dialog_set_default_response(d, GTK_RESPONSE_OK);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    g_object_set(grid, "margin", 14, NULL);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(d)), grid, TRUE, TRUE, 0);
    int r = 0;
    p->why = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(p->why), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(p->why), "error");
    gtk_grid_attach(GTK_GRID(grid), p->why, 0, r++, 2, 1);

    p->name = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->name), _("as it shows in the Computer column"));
    row(grid, &r, _("Name"), p->name, NULL);
    p->type = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->type), "sftp", _("sftp: SSH (encrypted)"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->type), "smb", _("smb: Windows or Samba share"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->type), "rsh", _("rsh: no encryption (trusted networks only)"));
    row(grid, &r, _("Kind"), p->type, NULL);
    p->host = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->host), _("server.example.org, 192.168.1.10, or a name from ~/.ssh/config"));
    row(grid, &r, _("Server"), p->host, NULL);
    p->port = gtk_entry_new();
    gtk_entry_set_input_purpose(GTK_ENTRY(p->port), GTK_INPUT_PURPOSE_DIGITS);
    gtk_entry_set_max_length(GTK_ENTRY(p->port), 5);
    gtk_entry_set_width_chars(GTK_ENTRY(p->port), 8);
    row(grid, &r, _("Port"), p->port, NULL);
    p->user = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->user), _("empty: as ~/.ssh/config says, or your own name"));
    row(grid, &r, _("User"), p->user, NULL);

    GtkWidget *lb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    p->login_pw = gtk_radio_button_new_with_label(NULL, _("Password"));
    p->login_key = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(p->login_pw), _("SSH key"));
    gtk_box_pack_start(GTK_BOX(lb), p->login_pw, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lb), p->login_key, FALSE, FALSE, 0);
    row(grid, &r, _("Log in with"), lb, p->rows_sftp);
    GtkWidget *kb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    p->keyfile = gtk_file_chooser_button_new(_("The key file"), GTK_FILE_CHOOSER_ACTION_OPEN);
    char *ssh = g_build_filename(g_get_home_dir(), ".ssh", NULL);
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(p->keyfile), g_file_test(ssh, G_FILE_TEST_IS_DIR) ? ssh : g_get_home_dir());
    gtk_file_chooser_set_show_hidden(GTK_FILE_CHOOSER(p->keyfile), TRUE);
    g_free(ssh);
    p->keyclear = gtk_button_new_from_icon_name("edit-clear-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(p->keyclear, _("None: ssh's own keys and agent"));
    g_signal_connect(p->keyclear, "clicked", G_CALLBACK(keyfile_clear), p);
    gtk_box_pack_start(GTK_BOX(kb), p->keyfile, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(kb), p->keyclear, FALSE, FALSE, 0);
    gtk_widget_set_tooltip_text(kb, _("None chosen: ssh uses its own keys, your agent and ~/.ssh/config, as always."));
    row(grid, &r, _("Key file"), kb, p->rows_sftp + 2);

    p->secret = net_secret_entry();
    g_signal_connect(p->secret, "icon-press", G_CALLBACK(secret_eye), p);   /* after the eye toggled it */
    p->secret_l = label(_("Password"));
    gtk_grid_attach(GTK_GRID(grid), p->secret_l, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), p->secret, 1, r++, 1, 1);
    p->remember = gtk_check_button_new_with_label(_("Remember it (encrypted, behind the master password)"));
    gtk_grid_attach(GTK_GRID(grid), p->remember, 1, r++, 1, 1);

    p->share = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->share), _("music, public, …"));
    row(grid, &r, _("Share"), p->share, p->rows_smb);
    p->domain = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->domain), _("usually empty (WORKGROUP)"));
    row(grid, &r, _("Domain"), p->domain, p->rows_smb + 2);
    p->folder = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->folder), _("empty: the top (sftp: /, smb: the share)"));
    row(grid, &r, _("Folder to open"), p->folder, NULL);
    p->rsh_note = gtk_label_new(_("No encryption: use only on networks you trust. rsh needs your name in the "
                                  "server's ~/.rhosts and OpenSSH's sftp-server there."));
    gtk_label_set_xalign(GTK_LABEL(p->rsh_note), 0);
    gtk_label_set_line_wrap(GTK_LABEL(p->rsh_note), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(p->rsh_note), 50);
    gtk_grid_attach(GTK_GRID(grid), p->rsh_note, 1, r++, 1, 1);

    if (orig) {
        gtk_entry_set_text(GTK_ENTRY(p->name), orig->name);
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->type), orig->type);
        gtk_entry_set_text(GTK_ENTRY(p->host), orig->host);
        if (orig->port > 0) {
            char ps[8];
            g_snprintf(ps, sizeof ps, "%d", orig->port);
            gtk_entry_set_text(GTK_ENTRY(p->port), ps);
        }
        gtk_entry_set_text(GTK_ENTRY(p->user), orig->user);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(orig->use_key ? p->login_key : p->login_pw), TRUE);
        if (*orig->keyfile)
            gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(p->keyfile), orig->keyfile);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(p->remember), orig->remember);
        gtk_entry_set_text(GTK_ENTRY(p->share), orig->share);
        gtk_entry_set_text(GTK_ENTRY(p->domain), orig->domain);
        gtk_entry_set_text(GTK_ENTRY(p->folder), orig->folder);
    } else {
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->type), "sftp");
    }
    g_signal_connect(p->type, "changed", G_CALLBACK(page_update), p);
    g_signal_connect(p->login_key, "toggled", G_CALLBACK(page_update), p);
    gtk_widget_show_all(p->d);
    gtk_widget_hide(p->why);
    page_update(NULL, p);

    gboolean changed = FALSE;
    for (;;) {
        int resp = gtk_dialog_run(d);
        if (resp == R_DELETE) {
            char *t = g_strdup_printf(_("Delete the connection “%s”?"), orig->name);
            if (confirm(GTK_WINDOW(p->d), t, _("Its stored password goes too. A server it is connected to stays "
                                               "connected until you let go of it."), _("Delete"))) {
                GError *err = NULL;
                if (orig->remember)
                    netpw_forget(GTK_WINDOW(p->d), orig->id);
                if (!net_conn_delete(orig->id, &err)) {
                    error_box(GTK_WINDOW(p->d), _("Couldn't save the connections"), err->message);
                    g_error_free(err);
                } else {
                    changed = TRUE;
                    g_free(t);
                    break;
                }
            }
            g_free(t);
            continue;
        }
        if (resp != GTK_RESPONSE_OK && resp != R_TEST && resp != R_CONNECT)
            break;
        char *why = NULL;
        NetConn *c = page_read(p, &why);
        if (!c) {
            gtk_label_set_text(GTK_LABEL(p->why), why);
            gtk_widget_show(p->why);
            g_free(why);
            continue;
        }
        gtk_widget_hide(p->why);
        const char *typed = gtk_entry_get_text(GTK_ENTRY(p->secret));
        if (resp == R_TEST || resp == R_CONNECT) {
            Win *w = n->w;
            if (resp == R_TEST)
                net_test(w, c, *typed ? typed : NULL, GTK_WINDOW(p->d));
            else
                net_connect_given(w, c, *typed ? typed : NULL, NULL, NULL);
            net_conn_free(c);
            if (resp == R_CONNECT && !w->dead)
                gtk_window_present(GTK_WINDOW(w->window));
            continue;
        }
        /* Save: the connection, then what becomes of its password */
        GError *err = NULL;
        if (!net_conn_save(c, &err)) {
            error_box(GTK_WINDOW(p->d), _("Couldn't save the connection"), err->message);
            g_error_free(err);
            net_conn_free(c);
            continue;
        }
        changed = TRUE;
        if (c->remember && *typed)
            netpw_set(GTK_WINDOW(p->d), c->id, typed);
        else if (!c->remember && orig && orig->remember)
            netpw_forget(GTK_WINDOW(p->d), c->id);
        net_conn_free(c);
        break;
    }
    gtk_entry_set_text(GTK_ENTRY(p->secret), "");
    gtk_widget_destroy(p->d);
    net_conn_free(p->orig);
    g_free(p);
    return changed;
}

/* ---- the Network tab --------------------------------------------------------------------------- */
static void on_new(GtkButton *b, NetSet *n)
{
    if (edit(n, top_of(GTK_WIDGET(b)), NULL))
        refresh_all();
}

static void on_edit(GtkButton *b, NetSet *n)
{
    GPtrArray *a = net_conns();
    NetConn *c = net_conn_find(a, g_object_get_data(G_OBJECT(b), "id"));
    if (c && edit(n, top_of(GTK_WIDGET(b)), c))
        refresh_all();
    g_ptr_array_unref(a);
}

static void on_delete(GtkButton *b, NetSet *n)
{
    GPtrArray *a = net_conns();
    NetConn *c = net_conn_find(a, g_object_get_data(G_OBJECT(b), "id"));
    GtkWindow *top = top_of(GTK_WIDGET(b));
    if (c) {
        char *t = g_strdup_printf(_("Delete the connection “%s”?"), c->name);
        if (confirm(top, t, _("Its stored password goes too. A server it is connected to stays connected "
                              "until you let go of it."), _("Delete"))) {
            GError *err = NULL;
            if (c->remember)
                netpw_forget(top, c->id);
            if (!net_conn_delete(c->id, &err)) {
                error_box(top, _("Couldn't save the connections"), err->message);
                g_error_free(err);
            }
            refresh_all();
        }
        g_free(t);
    }
    g_ptr_array_unref(a);
}

static void on_connect(GtkButton *b, NetSet *n)
{
    const char *mount = g_object_get_data(G_OBJECT(b), "mount");
    if (mount) {
        net_disconnect(n->w, mount);
        return;
    }
    GPtrArray *a = net_conns();
    NetConn *c = net_conn_find(a, g_object_get_data(G_OBJECT(b), "id"));
    if (c && !n->w->dead) {
        net_connect(n->w, c, NULL, NULL);
        gtk_window_present(GTK_WINDOW(n->w->window));
    }
    g_ptr_array_unref(a);
}

static void on_change_master(GtkButton *b, NetSet *n)
{
    if (netpw_change_master(top_of(GTK_WIDGET(b))))
        win_status(n->w, _("The master password was changed."));
    fill(n);
}

static void on_forget_all(GtkButton *b, NetSet *n)
{
    GtkWindow *top = top_of(GTK_WIDGET(b));
    if (!confirm(top, _("Forget all stored passwords?"),
                 _("The password file is deleted, and with it every stored password and the master password. "
                   "The connections stay; their passwords are asked again when you connect, and you can "
                   "remember them anew (with a new master password)."), _("Forget all")))
        return;
    if (!netpw_forget_all())
        error_box(top, _("Couldn't delete the password file"), g_strerror(errno));
    refresh_all();
}

static void on_host_toggled(GtkToggleButton *t, NetSet *n)
{
    net_host_set_hidden(g_object_get_data(G_OBJECT(t), "host"), !gtk_toggle_button_get_active(t));
    computer_refresh_all();
}

static void clear(GtkWidget *box)
{
    GList *kids = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList *l = kids; l; l = l->next)
        gtk_widget_destroy(l->data);
    g_list_free(kids);
}

static GtkWidget *small_button(const char *text, const char *tip, GCallback cb, NetSet *n)
{
    GtkWidget *b = gtk_button_new_with_label(text);
    if (tip)
        gtk_widget_set_tooltip_text(b, tip);
    g_signal_connect(b, "clicked", cb, n);
    return b;
}

static void fill(NetSet *n)
{
    clear(n->list);
    GPtrArray *a = net_conns();
    if (!a->len) {
        GtkWidget *l = gtk_label_new(_("None yet. “New connection…” sets one up: the server, how to log in, "
                                       "and the folder to open."));
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
        gtk_widget_set_opacity(l, 0.7);
        gtk_box_pack_start(GTK_BOX(n->list), l, FALSE, FALSE, 0);
    }
    for (guint i = 0; i < a->len; i++) {
        NetConn *c = a->pdata[i];
        GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        char *mp = net_conn_mount(c), *url = net_conn_url(c);
        gboolean on = mp && net_mounted(mp);
        GtkWidget *icon = gtk_image_new_from_icon_name(on ? "folder-remote" : "network-server", GTK_ICON_SIZE_LARGE_TOOLBAR);
        GtkWidget *txt = gtk_label_new(NULL);
        char *m = g_markup_printf_escaped("<b>%s</b>%s\n<small>%s%s</small>", c->name, on ? _("  ● connected") : "", url,
                                          !c->remember ? "" : c->use_key ? _(" · passphrase remembered") : _(" · password remembered"));
        gtk_label_set_markup(GTK_LABEL(txt), m);
        g_free(m);
        gtk_label_set_xalign(GTK_LABEL(txt), 0);
        gtk_label_set_ellipsize(GTK_LABEL(txt), PANGO_ELLIPSIZE_END);
        GtkWidget *cb = small_button(on ? _("Disconnect") : _("Connect"), NULL, G_CALLBACK(on_connect), n);
        g_object_set_data_full(G_OBJECT(cb), "id", g_strdup(c->id), g_free);
        if (on)
            g_object_set_data_full(G_OBJECT(cb), "mount", g_strdup(mp), g_free);
        GtkWidget *eb = small_button(_("Edit…"), NULL, G_CALLBACK(on_edit), n);
        g_object_set_data_full(G_OBJECT(eb), "id", g_strdup(c->id), g_free);
        GtkWidget *x = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
        gtk_button_set_relief(GTK_BUTTON(x), GTK_RELIEF_NONE);
        gtk_widget_set_tooltip_text(x, _("Delete this connection"));
        g_object_set_data_full(G_OBJECT(x), "id", g_strdup(c->id), g_free);
        g_signal_connect(x, "clicked", G_CALLBACK(on_delete), n);
        gtk_box_pack_start(GTK_BOX(r), icon, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(r), txt, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(r), cb, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(r), eb, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(r), x, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(n->list), r, FALSE, FALSE, 0);
        g_free(mp);
        g_free(url);
    }
    g_ptr_array_unref(a);
    gtk_widget_show_all(n->list);

    gboolean have = netpw_exists();
    gtk_label_set_text(GTK_LABEL(n->pw_state),
                       !have ? _("No passwords stored. The first “Remember it” asks you to choose a master password.")
                       : netpw_unlocked() ? _("Stored passwords: open until millerX quits.")
                                          : _("Stored passwords: locked. The master password opens them when one is needed."));
    gtk_widget_set_sensitive(n->pw_change, have);
    gtk_widget_set_sensitive(n->pw_forget, have);

    clear(n->hosts);
    GPtrArray *h = net_ssh_hosts();
    if (!h->len) {
        GtkWidget *l = gtk_label_new(_("~/.ssh/config names no servers."));
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_widget_set_opacity(l, 0.7);
        gtk_box_pack_start(GTK_BOX(n->hosts), l, FALSE, FALSE, 0);
    }
    for (guint i = 0; i + 1 < h->len; i += 2) {
        const char *name = h->pdata[i], *where = h->pdata[i + 1];
        char *t = strcmp(name, where) ? g_strdup_printf("%s  (%s)", name, where) : g_strdup(name);
        GtkWidget *cb = gtk_check_button_new_with_label(t);
        g_free(t);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), !net_host_hidden(name, where));
        g_object_set_data_full(G_OBJECT(cb), "host", g_strdup(name), g_free);
        g_signal_connect(cb, "toggled", G_CALLBACK(on_host_toggled), n);
        gtk_box_pack_start(GTK_BOX(n->hosts), cb, FALSE, FALSE, 0);
    }
    g_ptr_array_unref(h);
    gtk_widget_show_all(n->hosts);
}

static GtkWidget *frame(GtkWidget *page, const char *title)
{
    GtkWidget *l = gtk_label_new(NULL);
    char *m = g_markup_printf_escaped("<b>%s</b>", title);
    gtk_label_set_markup(GTK_LABEL(l), m);
    g_free(m);
    GtkWidget *f = gtk_frame_new(NULL);
    gtk_frame_set_label_widget(GTK_FRAME(f), l);
    gtk_frame_set_label_align(GTK_FRAME(f), 0, 0.5);
    gtk_widget_set_margin_start(l, 8);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    g_object_set(box, "margin", 10, NULL);
    gtk_container_add(GTK_CONTAINER(f), box);
    gtk_box_pack_start(GTK_BOX(page), f, FALSE, FALSE, 0);
    return box;
}

static void netset_gone(GtkWidget *page, NetSet *n)
{
    OPEN = g_list_remove(OPEN, n);
    win_unref(n->w);
    g_free(n);
}

GtkWidget *netset_page(Win *w, int max_h)
{
    NetSet *n = g_new0(NetSet, 1);
    n->w = win_ref(w);
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *intro = gtk_label_new(_("sftp, smb and rsh servers as folders every program can open. "
                                       "Connected ones are in the Computer column."));
    gtk_label_set_xalign(GTK_LABEL(intro), 0);
    gtk_label_set_line_wrap(GTK_LABEL(intro), TRUE);
    gtk_widget_set_opacity(intro, 0.75);
    gtk_box_pack_start(GTK_BOX(page), intro, FALSE, FALSE, 0);

    GtkWidget *cb = frame(page, _("Connections"));
    n->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *sc = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sc), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sc), MAX(200, max_h / 2));
    gtk_container_add(GTK_CONTAINER(sc), n->list);
    gtk_box_pack_start(GTK_BOX(cb), sc, FALSE, FALSE, 0);
    GtkWidget *nb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(nb), small_button(_("New connection…"), NULL, G_CALLBACK(on_new), n), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cb), nb, FALSE, FALSE, 0);

    GtkWidget *pb = frame(page, _("Passwords"));
    n->pw_state = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(n->pw_state), 0);
    gtk_label_set_line_wrap(GTK_LABEL(n->pw_state), TRUE);
    gtk_box_pack_start(GTK_BOX(pb), n->pw_state, FALSE, FALSE, 0);
    GtkWidget *pbb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    n->pw_change = small_button(_("Change master password…"), NULL, G_CALLBACK(on_change_master), n);
    n->pw_forget = small_button(_("Forget all passwords…"),
                                _("For a forgotten master password: the stored passwords go, the connections stay."),
                                G_CALLBACK(on_forget_all), n);
    gtk_box_pack_start(GTK_BOX(pbb), n->pw_change, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pbb), n->pw_forget, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pb), pbb, FALSE, FALSE, 0);
    GtkWidget *how = gtk_label_new(_("Encrypted in ~/.config/millerx/servers.pw (libsodium: Argon2id, XChaCha20-Poly1305). "
                                     "Without the master password nobody can read them, millerX neither."));
    gtk_label_set_xalign(GTK_LABEL(how), 0);
    gtk_label_set_line_wrap(GTK_LABEL(how), TRUE);
    gtk_widget_set_opacity(how, 0.7);
    gtk_box_pack_start(GTK_BOX(pb), how, FALSE, FALSE, 0);

    GtkWidget *hb = frame(page, _("Servers from ~/.ssh/config (ticked: shown in Computer)"));
    n->hosts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_pack_start(GTK_BOX(hb), n->hosts, FALSE, FALSE, 0);
    GtkWidget *gh = gtk_label_new(_("Git hosts (github.com, gitlab.com, codeberg.org …) start hidden: their ssh only "
                                    "speaks git."));
    gtk_label_set_xalign(GTK_LABEL(gh), 0);
    gtk_label_set_line_wrap(GTK_LABEL(gh), TRUE);
    gtk_widget_set_opacity(gh, 0.7);
    gtk_box_pack_start(GTK_BOX(hb), gh, FALSE, FALSE, 0);

    OPEN = g_list_prepend(OPEN, n);
    g_signal_connect(page, "destroy", G_CALLBACK(netset_gone), n);
    fill(n);
    return page;
}

/* ---- Connect to server… --------------------------------------------------------------------------- */
void net_connect_window(Win *w)
{
    GtkWidget *d = gtk_dialog_new_with_buttons(_("Connect to server"), GTK_WINDOW(w->window), GTK_DIALOG_MODAL,
                                               _("Saved connections…"), 1, _("Cancel"), GTK_RESPONSE_CANCEL,
                                               _("Connect"), GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    g_object_set(box, "margin", 12, "spacing", 8, NULL);
    GtkWidget *l = gtk_label_new(_("sftp://you@server/folder (your ssh keys and ~/.ssh/config work as they are), "
                                   "smb://server/share, or rsh://server (no encryption: only on networks you "
                                   "trust). A saved connection's address uses its stored password."));
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 56);
    gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(e), "sftp://");
    gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(e), 44);
    /* the saved connections' and ssh servers' addresses as suggestions */
    GtkListStore *st = gtk_list_store_new(1, G_TYPE_STRING);
    GPtrArray *a = net_conns();
    for (guint i = 0; i < a->len; i++) {
        char *u = net_conn_url(a->pdata[i]);
        gtk_list_store_insert_with_values(st, NULL, -1, 0, u, -1);
        g_free(u);
    }
    g_ptr_array_unref(a);
    GPtrArray *h = net_ssh_hosts();
    for (guint i = 0; i + 1 < h->len; i += 2)
        if (!net_host_hidden(h->pdata[i], h->pdata[i + 1])) {
            char *u = g_strdup_printf("sftp://%s/", (char *) h->pdata[i]);
            gtk_list_store_insert_with_values(st, NULL, -1, 0, u, -1);
            g_free(u);
        }
    g_ptr_array_unref(h);
    GtkEntryCompletion *comp = gtk_entry_completion_new();
    gtk_entry_completion_set_model(comp, GTK_TREE_MODEL(st));
    gtk_entry_completion_set_text_column(comp, 0);
    gtk_entry_completion_set_minimum_key_length(comp, 1);
    gtk_entry_set_completion(GTK_ENTRY(e), comp);
    g_object_unref(comp);
    g_object_unref(st);
    gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
    gtk_widget_show_all(d);
    gtk_widget_grab_focus(e);
    gtk_editable_set_position(GTK_EDITABLE(e), -1);
    int r = gtk_dialog_run(GTK_DIALOG(d));
    char *addr = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))));
    gtk_widget_destroy(d);
    if (r == 1) {
        dialog_settings_at(w, "network");
    } else if (r == GTK_RESPONSE_OK && *addr) {
        if (net_is_url(addr))
            net_open_url(w, addr, NULL, NULL);
        else if (strstr(addr, "://"))
            places_gvfs_connect(w, addr);       /* ftp://, dav://: GVfs, where it is installed */
        else
            win_error(w, _("Not a server address"),
                      _("Start it with sftp://, smb:// or rsh://, for example sftp://you@server/folder."));
    }
    g_free(addr);
}
