/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* The network places' passwords: ~/.config/millerx/servers.pw, encrypted, behind a master password
 * (Mi, 2026-11-29: like FileZilla's, but really locked; no keyring is pushed on anybody).
 *
 * libsodium does all the cryptography, none of it is ours: Argon2id turns the master password into
 * the key (slow on purpose, so guessing costs), XChaCha20-Poly1305 encrypts the file and notices any
 * change to it. The file: "MXPW1\n", the salt, Argon2id's two costs, the nonce, then the sealed text
 * (a GKeyFile: [passwords] connection-id = the secret in base64). A new salt and nonce on every write.
 *
 * The master password is asked once per run, the first time a stored password is needed, and the key
 * stays in locked memory (sodium_malloc) until millerX quits. Without the master password there is no
 * way in: "Forget all passwords" deletes the file, the connections stay. */
#include "millerx.h"
#include <sodium.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#define MAGIC "MXPW1\n"
#define MAGIC_LEN 6
#define SALT_LEN crypto_pwhash_SALTBYTES
#define NONCE_LEN crypto_aead_xchacha20poly1305_ietf_NPUBBYTES
#define KEY_LEN crypto_aead_xchacha20poly1305_ietf_KEYBYTES
/* about half a second and 128 MiB on a laptop: once per run, so it can cost */
#define OPS 3ULL
#define MEM (128ULL * 1024 * 1024)

static unsigned char *KEY;          /* sodium_malloc'd while unlocked; NULL when locked */
static unsigned char SALT[SALT_LEN];
static guint64 OPS_USED = OPS, MEM_USED = MEM;
static GKeyFile *PW;                /* the open file's contents while unlocked */
static gboolean READY;

static char *pw_file(void)
{
    return g_build_filename(g_get_user_config_dir(), "millerx", "servers.pw", NULL);
}

gboolean netpw_exists(void)
{
    char *f = pw_file();
    gboolean e = g_file_test(f, G_FILE_TEST_EXISTS);
    g_free(f);
    return e;
}

gboolean netpw_unlocked(void)
{
    return KEY != NULL;
}

static gboolean init(void)
{
    if (!READY)
        READY = sodium_init() >= 0;
    return READY;
}

static void lock(void)
{
    if (KEY) {
        sodium_free(KEY);           /* wipes it */
        KEY = NULL;
    }
    g_clear_pointer(&PW, g_key_file_free);
}

static gboolean derive(const char *master, const unsigned char *salt, guint64 ops, guint64 mem)
{
    unsigned char *k = sodium_malloc(KEY_LEN);
    if (!k)
        return FALSE;
    if (crypto_pwhash(k, KEY_LEN, master, strlen(master), salt, ops, (size_t) mem, crypto_pwhash_ALG_ARGON2ID13)) {
        sodium_free(k);             /* out of memory */
        return FALSE;
    }
    if (KEY)
        sodium_free(KEY);
    KEY = k;
    return TRUE;
}

/* the file opened with this master password: TRUE and PW filled; FALSE: wrong, or not ours */
static gboolean open_with(const char *master, GError **err)
{
    char *f = pw_file(), *data = NULL;
    gsize len = 0;
    gboolean ok = g_file_get_contents(f, &data, &len, err);
    g_free(f);
    if (!ok)
        return FALSE;
    const gsize head = MAGIC_LEN + SALT_LEN + 16 + NONCE_LEN;
    if (len < head + crypto_aead_xchacha20poly1305_ietf_ABYTES || memcmp(data, MAGIC, MAGIC_LEN)) {
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s", _("The password file isn't one of millerX's."));
        g_free(data);
        return FALSE;
    }
    const unsigned char *p = (const unsigned char *) data + MAGIC_LEN;
    guint64 ops, mem;
    memcpy(&ops, p + SALT_LEN, 8);
    memcpy(&mem, p + SALT_LEN + 8, 8);
    ops = GUINT64_FROM_LE(ops);
    mem = GUINT64_FROM_LE(mem);
    if (ops < crypto_pwhash_OPSLIMIT_MIN || ops > 64 || mem < crypto_pwhash_MEMLIMIT_MIN || mem > (4ULL << 30)) {
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s", _("The password file isn't one of millerX's."));
        g_free(data);
        return FALSE;
    }
    if (!derive(master, p, ops, mem)) {
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "%s", _("Not enough memory to open the password file."));
        g_free(data);
        return FALSE;
    }
    const unsigned char *nonce = p + SALT_LEN + 16, *sealed = (const unsigned char *) data + head;
    gsize slen = len - head;
    unsigned char *plain = sodium_malloc(slen);
    unsigned long long plen = 0;
    ok = plain && !crypto_aead_xchacha20poly1305_ietf_decrypt(plain, &plen, NULL, sealed, slen, (const unsigned char *) MAGIC,
                                                              MAGIC_LEN, nonce, KEY);
    if (ok) {
        GKeyFile *kf = g_key_file_new();
        ok = g_key_file_load_from_data(kf, (const char *) plain, (gsize) plen, G_KEY_FILE_NONE, NULL);
        if (ok) {
            g_clear_pointer(&PW, g_key_file_free);
            PW = kf;
            memcpy(SALT, p, SALT_LEN);
            OPS_USED = ops;
            MEM_USED = mem;
        } else {
            g_key_file_free(kf);
        }
    }
    if (plain)
        sodium_free(plain);
    g_free(data);
    if (!ok) {
        lock();
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, "%s", _("Wrong master password."));
    }
    return ok;
}

/* PW sealed with KEY into the file (a temp file, then renamed: a crash leaves the old one) */
static gboolean write_out(GError **err)
{
    if (!KEY || !PW)
        return FALSE;
    gsize plen = 0;
    char *plain = g_key_file_to_data(PW, &plen, NULL);
    unsigned char nonce[NONCE_LEN];
    randombytes_buf(nonce, sizeof nonce);
    gsize slen = plen + crypto_aead_xchacha20poly1305_ietf_ABYTES;
    gsize head = MAGIC_LEN + SALT_LEN + 16 + NONCE_LEN;
    unsigned char *out = g_malloc(head + slen);
    memcpy(out, MAGIC, MAGIC_LEN);
    memcpy(out + MAGIC_LEN, SALT, SALT_LEN);
    guint64 ops = GUINT64_TO_LE(OPS_USED), mem = GUINT64_TO_LE(MEM_USED);
    memcpy(out + MAGIC_LEN + SALT_LEN, &ops, 8);
    memcpy(out + MAGIC_LEN + SALT_LEN + 8, &mem, 8);
    memcpy(out + MAGIC_LEN + SALT_LEN + 16, nonce, NONCE_LEN);
    unsigned long long sl = 0;
    crypto_aead_xchacha20poly1305_ietf_encrypt(out + head, &sl, (unsigned char *) plain, plen, (const unsigned char *) MAGIC,
                                               MAGIC_LEN, NULL, nonce, KEY);
    sodium_memzero(plain, plen);
    g_free(plain);
    char *f = pw_file(), *dir = g_path_get_dirname(f), *tmp = g_strconcat(f, ".new", NULL);
    g_mkdir_with_parents(dir, 0700);
    gboolean ok = FALSE;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd >= 0) {
        gsize total = head + (gsize) sl, done = 0;
        while (done < total) {
            ssize_t n = write(fd, out + done, total - done);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            done += (gsize) n;
        }
        ok = done == total && fsync(fd) == 0;
        ok = close(fd) == 0 && ok;
        ok = ok && rename(tmp, f) == 0;
    }
    if (!ok) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno), "%s: %s", f, g_strerror(errno));
        unlink(tmp);
    }
    g_free(out);
    g_free(tmp);
    g_free(dir);
    g_free(f);
    return ok;
}

/* ---- the master password's windows ---------------------------------------------------------- */
static GtkWidget *secret_entry(void)
{
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
    gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(e), 30);
    return e;
}

static GtkWidget *note(const char *text, double opacity)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 52);
    gtk_widget_set_opacity(l, opacity);
    return l;
}

/* asks for a master password (twice when new); NULL when cancelled. Free with netpw_wipe */
static char *ask_master(GtkWindow *parent, gboolean is_new, const char *why)
{
    GtkWidget *d = gtk_dialog_new_with_buttons(is_new ? _("Choose a master password") : _("Master password"), parent,
                                               GTK_DIALOG_MODAL, _("Cancel"), GTK_RESPONSE_CANCEL,
                                               is_new ? _("Set") : _("Unlock"), GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    g_object_set(box, "margin", 12, "spacing", 8, NULL);
    const char *text = is_new ? _("millerX keeps your server passwords in one encrypted file, locked with a master "
                                  "password. You type it once each time millerX runs, when a stored password is "
                                  "first needed. Nobody can open the file without it: not even millerX, so don't "
                                  "lose it (forgetting it only means typing the server passwords again).")
                              : _("The server passwords are locked. The master password opens them until millerX quits.");
    gtk_box_pack_start(GTK_BOX(box), note(text, 1), FALSE, FALSE, 0);
    GtkWidget *warn = note(why ? why : "", 1);
    gtk_style_context_add_class(gtk_widget_get_style_context(warn), "error");
    gtk_box_pack_start(GTK_BOX(box), warn, FALSE, FALSE, 0);
    GtkWidget *e1 = secret_entry(), *e2 = is_new ? secret_entry() : NULL;
    gtk_entry_set_placeholder_text(GTK_ENTRY(e1), _("Master password"));
    gtk_box_pack_start(GTK_BOX(box), e1, FALSE, FALSE, 0);
    if (e2) {
        gtk_entry_set_placeholder_text(GTK_ENTRY(e2), _("The same again"));
        gtk_box_pack_start(GTK_BOX(box), e2, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(d);
    gtk_widget_set_visible(warn, why != NULL);
    char *res = NULL;
    while (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        const char *a = gtk_entry_get_text(GTK_ENTRY(e1));
        if (is_new && strcmp(a, gtk_entry_get_text(GTK_ENTRY(e2)))) {
            gtk_label_set_text(GTK_LABEL(warn), _("The two aren't the same."));
        } else if (is_new && g_utf8_strlen(a, -1) < 8) {
            gtk_label_set_text(GTK_LABEL(warn), _("At least 8 characters, please: it guards all your server passwords."));
        } else if (*a) {
            res = g_strdup(a);
            break;
        }
        gtk_widget_show(warn);
    }
    gtk_entry_set_text(GTK_ENTRY(e1), "");      /* GTK's own copy, as far as we can reach it */
    if (e2)
        gtk_entry_set_text(GTK_ENTRY(e2), "");
    gtk_widget_destroy(d);
    return res;
}

void netpw_wipe(char *s)
{
    if (s) {
        sodium_memzero(s, strlen(s));
        g_free(s);
    }
}

/* a new, empty file under a new master password */
static gboolean create(GtkWindow *parent)
{
    char *m = ask_master(parent, TRUE, NULL);
    if (!m)
        return FALSE;
    randombytes_buf(SALT, sizeof SALT);
    OPS_USED = OPS;
    MEM_USED = MEM;
    gboolean ok = derive(m, SALT, OPS_USED, MEM_USED);
    netpw_wipe(m);
    if (!ok)
        return FALSE;
    g_clear_pointer(&PW, g_key_file_free);
    PW = g_key_file_new();
    GError *err = NULL;
    if (!write_out(&err)) {
        GtkWidget *e = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s",
                                              _("Couldn't save the password file"));
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(e), "%s", err->message);
        gtk_dialog_run(GTK_DIALOG(e));
        gtk_widget_destroy(e);
        g_error_free(err);
        lock();
        return FALSE;
    }
    return TRUE;
}

gboolean netpw_unlock(GtkWindow *parent)
{
    if (KEY)
        return TRUE;
    if (!init() || !netpw_exists())
        return FALSE;
    char *why = NULL;
    for (;;) {
        char *m = ask_master(parent, FALSE, why);
        g_free(why);
        why = NULL;
        if (!m)
            return FALSE;
        GError *err = NULL;
        gboolean ok = open_with(m, &err);
        netpw_wipe(m);
        if (ok)
            return TRUE;
        why = g_strdup(err->message);
        gboolean wrong = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
        g_error_free(err);
        if (!wrong) {               /* damaged, or not ours: asking again won't help */
            GtkWidget *e = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s",
                                                  _("Couldn't open the password file"));
            gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(e), "%s", why);
            gtk_dialog_run(GTK_DIALOG(e));
            gtk_widget_destroy(e);
            g_free(why);
            return FALSE;
        }
    }
}

/* the stored secret of a connection (unlocks first, asking); NULL when there is none or it stays locked */
char *netpw_get(GtkWindow *parent, const char *id)
{
    if (!netpw_exists() || !netpw_unlock(parent))
        return NULL;
    char *b64 = g_key_file_get_string(PW, "passwords", id, NULL);
    if (!b64)
        return NULL;
    gsize n = 0;
    guchar *raw = g_base64_decode(b64, &n);
    sodium_memzero(b64, strlen(b64));
    g_free(b64);
    char *s = g_strndup((const char *) raw, n);
    sodium_memzero(raw, n);
    g_free(raw);
    return s;
}

/* is one stored for it? (without unlocking: only when the file is open already, else "maybe") */
gboolean netpw_has(const char *id)
{
    return PW && g_key_file_has_key(PW, "passwords", id, NULL);
}

/* stores it (a new master password is chosen first when there is no file yet) */
gboolean netpw_set(GtkWindow *parent, const char *id, const char *secret)
{
    if (!init())
        return FALSE;
    if (!netpw_exists() ? !create(parent) : !netpw_unlock(parent))
        return FALSE;
    char *b64 = g_base64_encode((const guchar *) secret, strlen(secret));
    g_key_file_set_string(PW, "passwords", id, b64);
    sodium_memzero(b64, strlen(b64));
    g_free(b64);
    GError *err = NULL;
    gboolean ok = write_out(&err);
    if (!ok) {
        GtkWidget *e = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s",
                                              _("Couldn't save the password file"));
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(e), "%s", err->message);
        gtk_dialog_run(GTK_DIALOG(e));
        gtk_widget_destroy(e);
        g_error_free(err);
    }
    return ok;
}

/* a connection's password gone (needs the file open; without it nothing can be changed in it) */
gboolean netpw_forget(GtkWindow *parent, const char *id)
{
    if (!netpw_exists())
        return TRUE;
    if (!netpw_unlock(parent))
        return FALSE;
    if (!g_key_file_remove_key(PW, "passwords", id, NULL))
        return TRUE;
    return write_out(NULL);
}

gboolean netpw_change_master(GtkWindow *parent)
{
    if (!netpw_exists() || !netpw_unlock(parent))
        return FALSE;
    char *m = ask_master(parent, TRUE, NULL);
    if (!m)
        return FALSE;
    unsigned char old_salt[SALT_LEN];
    memcpy(old_salt, SALT, SALT_LEN);
    unsigned char *old_key = KEY;
    KEY = NULL;
    randombytes_buf(SALT, sizeof SALT);
    OPS_USED = OPS;
    MEM_USED = MEM;
    gboolean ok = derive(m, SALT, OPS_USED, MEM_USED);
    netpw_wipe(m);
    if (ok)
        ok = write_out(NULL);
    if (ok) {
        sodium_free(old_key);
    } else {                        /* the old one stays as it was */
        if (KEY)
            sodium_free(KEY);
        KEY = old_key;
        memcpy(SALT, old_salt, SALT_LEN);
    }
    return ok;
}

/* the file gone, every stored password with it; the connections stay */
gboolean netpw_forget_all(void)
{
    lock();
    char *f = pw_file();
    gboolean ok = unlink(f) == 0 || errno == ENOENT;
    g_free(f);
    return ok;
}

void netpw_lock(void)
{
    lock();
}
