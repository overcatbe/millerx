/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* millerx-mount: network places as folders every program can open.
 *
 *   millerx-mount [--password-stdin] [--secret-is-passphrase] [--identity FILE] [--domain DOMAIN] URL
 *        URL: sftp://[user@]host[:port][/path], smb://[user@]host[:port]/share[/path],
 *             rsh://[user@]host[/path]; mounts it and prints the folder to open (one line)
 *   millerx-mount --list                              what is mounted: folder TAB address
 *   millerx-mount --unmount FOLDER|ADDRESS            lets go of it
 *   millerx-mount --clean                             folders left over (a crash, a dead connection)
 *
 * Exit: 0 mounted; 1 it failed (why, one line on stderr); 2 not an address or option it takes;
 * 3 a tool is missing, or there's no place for the folders; 4 the password (or the key's passphrase)
 * given on stdin wasn't accepted; 5 you cancelled a question.
 *
 * It doesn't speak the protocols itself: it unites the tools that do, and does what is around them.
 * sftp: sshfs (FUSE, no root), so your ssh keys, agent and ~/.ssh/config work as they are. ssh's
 * questions come back to us (we are its SSH_ASKPASS): the password millerX handed us on stdin goes
 * to ssh over a socket only we can reach (never in argv, the environment or a file); anything else (a
 * new server's fingerprint, a password nobody gave us) is asked in millerX's own window
 * (millerx --askpass). No keyring here: millerX keeps its passwords itself.
 * smb: the kernel's cifs, mounted by millerx-mount-root through pkexec (only root may mount it).
 * rsh: sftp over rsh, for networks you trust (no encryption).
 * Mounts live in $XDG_RUNTIME_DIR/millerx/net/<user@host>, 0700. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <mntent.h>
#include <netdb.h>
#include <poll.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef ENABLE_NLS
#include <libintl.h>
#define _(s) gettext(s)
#else
#define _(s) (s)
#endif

#ifndef MILLERX_BINDIR
#define MILLERX_BINDIR "/usr/local/bin"
#endif
#ifndef MILLERX_LIBEXECDIR
#define MILLERX_LIBEXECDIR "/usr/local/libexec"
#endif
#ifndef MILLERX_ASKER                   /* who asks you: millerX's own window */
#define MILLERX_ASKER MILLERX_BINDIR "/millerx"
#endif
#define ROOT_HELPER MILLERX_LIBEXECDIR "/millerx-mount-root"

typedef struct {
    char user[64], host[256], path[1024], share[128];
    int port, smb;                      /* smb: smb://[user@]host[:port]/share[/path] */
    int rsh;                            /* rsh://[user@]host[/path]: sftp over rsh, unencrypted */
} Url;

/* what millerX handed us: the secret (one line on stdin), what it is for, and the options */
static char SECRET[1024];
static int HAVE_SECRET, SECRET_IS_PASSPHRASE;
static const char *IDENTITY, *DOMAIN;

/* %20 and such, as a browser or a file manager writes them */
static void undo_percent(char *s)
{
    char *o = s;
    for (char *i = s; *i; i++) {
        unsigned v;
        if (*i == '%' && isxdigit((unsigned char) i[1]) && isxdigit((unsigned char) i[2]) && sscanf(i + 1, "%2x", &v) == 1 && v) {
            *o++ = (char) v;
            i += 2;
        } else {
            *o++ = *i;
        }
    }
    *o = 0;
}

static int ok_chars(const char *s, const char *extra)
{
    if (!*s || *s == '-')               /* never something ssh could take for an option */
        return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char) *s) && !strchr(extra, *s))
            return 0;
    return 1;
}

/* "." or "..": as a name it would be a folder above the mount (its folder is named after the
 * address: sftp://.. would mount over millerX's own runtime folder); in a path it walks out of the
 * mount, so a window would show a local folder as the server's */
static int dots(const char *s)
{
    return !strcmp(s, ".") || !strcmp(s, "..");
}

static int path_walks_out(const char *path)
{
    for (const char *p = path; *p;) {
        while (*p == '/')
            p++;
        const char *e = strchr(p, '/');
        size_t n = e ? (size_t) (e - p) : strlen(p);
        if ((n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.'))
            return 1;
        p += n;
    }
    return 0;
}

/* sftp://[user@]host[:port][/path]; 0 with why when it isn't one */
static int url_parse(const char *url, Url *u, const char **why)
{
    memset(u, 0, sizeof *u);
    u->smb = !strncmp(url, "smb://", 6);
    u->rsh = !strncmp(url, "rsh://", 6);
    if (strncmp(url, "sftp://", 7) && !u->smb && !u->rsh) {
        *why = _("Only sftp://, smb:// and rsh:// addresses, like sftp://you@server/folder or smb://server/share.");
        return 0;
    }
    const char *p = url + (u->smb || u->rsh ? 6 : 7), *slash = strchr(p, '/');
    char auth[512];
    snprintf(auth, sizeof auth, "%.*s", (int) (slash ? slash - p : (long) strlen(p)), p);
    snprintf(u->path, sizeof u->path, "%s", slash ? slash : "");  /* absolute, as GVfs has it; none: your home */
    char *at = strrchr(auth, '@'), *hp = auth;
    if ((at && (size_t) (at - auth) >= sizeof u->user) || strlen(at ? at + 1 : auth) >= sizeof u->host) {
        *why = _("That name or server is too long for an address.");   /* never cut short: another one */
        return 0;
    }
    if (at) {
        *at = 0;
        snprintf(u->user, sizeof u->user, "%s", auth);
        hp = at + 1;
    }                                   /* no user: ssh's config decides (sftp://vlgr/ as `ssh vlgr`) */
    char *colon = hp[0] == '[' ? strchr(hp, ']') : hp;  /* [v6::addr]:port */
    colon = colon ? strrchr(colon, ':') : NULL;
    if (colon) {
        *colon = 0;
        u->port = atoi(colon + 1);
        if (u->port <= 0 || u->port > 65535) {
            *why = _("That port isn't a number from 1 to 65535.");
            return 0;
        }
    }
    snprintf(u->host, sizeof u->host, "%s", hp);
    if ((*u->user && !ok_chars(u->user, "._-")) ||
        (!ok_chars(u->host, ".-_") && !(u->host[0] == '[' && ok_chars(u->host + 1, ":]")))) {
        *why = _("That name or server has characters an address can't have.");
        return 0;
    }
    if (dots(u->user) || dots(u->host)) {
        *why = _("That name or server has characters an address can't have.");
        return 0;
    }
    if (strpbrk(u->path, "\n\r")) {
        *why = _("A folder name with a line break can't be reached.");
        return 0;
    }
    char decoded[sizeof u->path];        /* %2e%2e is .. too */
    snprintf(decoded, sizeof decoded, "%s", u->path);
    undo_percent(decoded);
    if (path_walks_out(u->path) || path_walks_out(decoded)) {
        *why = _("A folder in the address can't be . or .. (it would lead out of the server's folders).");
        return 0;
    }
    if (u->rsh && u->port) {
        *why = _("rsh always uses its own port; an rsh:// address has none.");
        return 0;
    }
    if (u->smb) {                       /* the first folder is the share, the rest is inside it */
        undo_percent(u->path);
        const char *sh = u->path + (u->path[0] == '/'), *end = strchr(sh, '/');
        snprintf(u->share, sizeof u->share, "%.*s", (int) (end ? end - sh : (long) strlen(sh)), sh);
        memmove(u->path, end ? end : "", strlen(end ? end : "") + 1);
        if (!*u->share) {
            *why = _("An smb address needs the share too: smb://server/share.");
            return 0;
        }
        if (!ok_chars(u->share, "._-$ ") || dots(u->share) || u->host[0] == '[' || strchr(u->host, '_')) {
            *why = _("That share or server has characters an smb address can't have.");
            return 0;
        }
    }
    return 1;
}

/* an smb share's folder name: smb:HOST:SHARE, smb:HOST:PORT:SHARE (millerx-mount-root makes the same) */
static void smb_name(const Url *u, char *out, size_t n)
{
    if (u->port && u->port != 445)
        snprintf(out, n, "smb:%s:%d:%s", u->host, u->port, u->share);
    else
        snprintf(out, n, "smb:%s:%s", u->host, u->share);
}

/* and back: smb:nas:music → smb://nas/music/ */
static void smb_address(const char *name, char *out, size_t n)
{
    const char *rest = name + 4, *last = strrchr(rest, ':');
    snprintf(out, n, "smb://%.*s/%s/", (int) (last ? last - rest : 0), rest, last ? last + 1 : rest);
}

/* who, as the folder name knows it, written as the address: vlgr, you@host, you@host:2222 */
static void who_of(const Url *u, char *out, size_t n)
{
    char port[16] = "";
    if (u->port)
        snprintf(port, sizeof port, ":%d", u->port);
    snprintf(out, n, "%s%s%s%s%s", u->rsh ? "rsh:" : "", u->user, *u->user ? "@" : "", u->host, port);
}

/* ---- rsh: sshfs runs us as its "ssh" (ssh_command), we run rsh host <the server's sftp-server> ---- */
/* where sftp-server lives on the usual systems (Slackware, Debian, Arch, Fedora …) */
#define RSH_SERVER "for p in /usr/libexec/sftp-server /usr/lib/openssh/sftp-server /usr/lib/ssh/sftp-server " \
                   "/usr/libexec/openssh/sftp-server /usr/lib64/ssh/sftp-server; do [ -x $p ] && exec $p; done; " \
                   "echo millerx-mount: no-sftp-server >&2; exit 1"

/* rsh tries again and again when nothing answers: knock on its port first, 5 s at most.
 * 0 answers; else what to say (the same words rsh would) */
static const char *rsh_knock(const char *host)
{
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM }, *ai = NULL, *i;
    if (getaddrinfo(host, "514", &hints, &ai) || !ai)
        return "Unknown host";
    const char *said = "Connection refused";
    for (i = ai; i; i = i->ai_next) {
        int fd = socket(i->ai_family, i->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
            continue;
        int r = connect(fd, i->ai_addr, i->ai_addrlen);
        if (r && errno == EINPROGRESS) {
            struct pollfd pf = { .fd = fd, .events = POLLOUT };
            int e = 0;
            socklen_t el = sizeof e;
            r = poll(&pf, 1, 5000) == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) && !e ? 0 : -1;
            if (r && !e)
                said = "timed out";
        }
        close(fd);
        if (!r) {
            said = NULL;
            break;
        }
    }
    freeaddrinfo(ai);
    return said;
}

static int rsh_wrap(int argc, char **argv)
{
    /* sshfs's ssh arguments: options, then -- (or not), the host, the subsystem; only the host counts */
    const char *host = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) {
            host = i + 1 < argc ? argv[i + 1] : NULL;
            break;
        }
        if (argv[i][0] != '-' && !host)
            host = argv[i];
    }
    if (!host || host[0] == '-') {
        fprintf(stderr, "millerx-mount: no host for rsh\n");
        return 2;
    }
    char hb[400], *user = NULL;
    snprintf(hb, sizeof hb, "%s", host);
    char *at = strrchr(hb, '@'), *h = hb;
    if (at) {
        *at = 0;
        user = hb;
        h = at + 1;
    }
#ifdef MILLERX_MOUNT_TESTS
    const char *prog = getenv("MILLERX_MOUNT_RSH_PROG");   /* the tests' own: only in a test build */
#else
    const char *prog = NULL;            /* an installed millerx-mount never runs another program for rsh */
#endif
    const char *errf0 = getenv("MILLERX_MOUNT_RSH_ERR");
    const char *knock = prog && *prog ? NULL : rsh_knock(h);
    if (knock) {
        FILE *ef = errf0 && *errf0 ? fopen(errf0, "a") : NULL;
        fprintf(ef ? ef : stderr, "rsh %s: %s\n", h, knock);
        if (ef)
            fclose(ef);
        return 1;
    }
    char *av[8];
    int a = 0;
    av[a++] = (char *) (prog && *prog ? prog : "rsh");
    if (user && *user) {
        av[a++] = (char *) "-l";
        av[a++] = user;
    }
    av[a++] = h;
    av[a++] = (char *) RSH_SERVER;
    av[a] = NULL;
    const char *errf = getenv("MILLERX_MOUNT_RSH_ERR");   /* sshfs swallows our stderr: rsh's words go here */
    int fd = errf && *errf ? open(errf, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
    if (fd >= 0) {
        dup2(fd, 2);                    /* dup2 clears close-on-exec for 2 */
        close(fd);
    }
    execvp(av[0], av);
    fprintf(stderr, "millerx-mount: rsh: %s\n", strerror(errno));
    return 127;
}

/* rsh's own last words */
static const char *rsh_explain(const char *err)
{
    if (strstr(err, "no-sftp-server"))
        return _("The server has no sftp-server program (OpenSSH's), which rsh:// needs there.");
    if (strstr(err, "Connection refused"))
        return _("Nothing answers rsh on that server (in.rshd isn't running there).");
    if (strstr(err, "timed out"))
        return _("The server doesn't answer.");
    if (strstr(err, "Permission denied") || strstr(err, "not allowed"))
        return _("The server didn't let you in: rsh needs your name in its ~/.rhosts or /etc/hosts.equiv.");
    if (strstr(err, "Unknown host") || strstr(err, "unknown host") || strstr(err, "Name or service not known"))
        return _("There's no server by that name.");
    if (strstr(err, "No such file or directory"))
        return _("That folder isn't there on the server.");
    return NULL;
}

static int net_dir(char *out, size_t n)
{
    const char *env = getenv("XDG_RUNTIME_DIR");
    char run[PATH_MAX];
    /* its real path: the mount table has that one, and "is it mounted" must compare the same */
    if (!env || !*env || !realpath(env, run))
        return 0;
    char ours[PATH_MAX];
    if (snprintf(ours, sizeof ours, "%s/millerx", run) >= (int) sizeof ours)
        return 0;
    mkdir(ours, 0700);
    if (snprintf(out, n, "%s/net", ours) >= (int) n)
        return 0;
    if (mkdir(out, 0700) && errno != EEXIST)
        return 0;
    struct stat st;                     /* ours, and nobody else's */
    return !lstat(out, &st) && S_ISDIR(st.st_mode) && st.st_uid == getuid();
}

static int mounted(const char *dir)
{
    FILE *f = setmntent("/proc/self/mounts", "r");
    struct mntent *e;
    int yes = 0;
    while (f && (e = getmntent(f)))
        yes |= !strcmp(e->mnt_dir, dir);
    if (f)
        endmntent(f);
    return yes;
}

/* ---- the secret for ssh: a socket in our own 0700 folder, answered by us while sshfs runs ---- */
/* one asker: "secret\n" in, the secret (the first time) or an empty line (every later time: ssh
 * asking again means it was refused, and an empty answer makes ssh give up instead of looping) */
static void serve_secret(int lfd, int *served)
{
    int c = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
    if (c < 0)
        return;
    struct ucred cr;
    socklen_t cl = sizeof cr;
    if (!getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &cl) && cr.uid == getuid()) {   /* only our own */
        char req[32];
        size_t l = 0;
        struct pollfd pf = { .fd = c, .events = POLLIN };
        while (l < sizeof req - 1 && poll(&pf, 1, 2000) == 1) {
            ssize_t r = read(c, req + l, 1);
            if (r <= 0 || req[l] == '\n')
                break;
            l++;
        }
        req[l] = 0;
        if (!strcmp(req, "secret")) {
            const char *give = *served == 0 ? SECRET : "";
            ssize_t w1 = write(c, give, strlen(give)), w2 = write(c, "\n", 1);
            (void) w1, (void) w2;
            (*served)++;
        }
    }
    close(c);
}

/* run argv, its words on stderr into err (and its exit status back). With lfd: answer the askers on
 * that socket meanwhile (served: how often the secret was asked for). sshfs's ssh lives on with our
 * pipe after sshfs itself is done, so we stop when sshfs is gone and its last words are read */
static int run_with(char *const *argv, char *err, size_t n, int lfd, int *served)
{
    int p[2];
    if (pipe2(p, O_CLOEXEC))
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 2);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, 0);
            dup2(nul, 1);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        return -1;
    }
    size_t len = 0;
    int open_ = 1, reaped = 0, st = 0;
    while (open_ || !reaped) {
        struct pollfd pf[2];
        int k = 0, li = -1;
        if (open_)
            pf[k++] = (struct pollfd) { .fd = p[0], .events = POLLIN };
        if (lfd >= 0) {
            li = k;
            pf[k++] = (struct pollfd) { .fd = lfd, .events = POLLIN };
        }
        int r = poll(pf, (nfds_t) k, reaped ? 300 : 200);
        if (r < 0 && errno != EINTR)
            break;
        if (r == 0 && reaped)           /* gone, and nothing more to read */
            break;
        if (r > 0 && open_ && pf[0].revents) {
            char sink[512];
            ssize_t got = len < n - 1 ? read(p[0], err + len, n - 1 - len) : read(p[0], sink, sizeof sink);
            if (got <= 0)
                open_ = 0;
            else if (len < n - 1)
                len += (size_t) got;
        }
        if (r > 0 && li >= 0 && (pf[li].revents & POLLIN))
            serve_secret(lfd, served);
        if (!reaped) {
            pid_t w = waitpid(pid, &st, WNOHANG);
            if (w == pid || (w < 0 && errno == ECHILD))
                reaped = 1;
        }
    }
    err[len] = 0;
    close(p[0]);
    if (!reaped)
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
            ;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int run(char *const *argv, char *err, size_t n)
{
    return run_with(argv, err, n, -1, NULL);
}

static int in_path(const char *prog)
{
    const char *path = getenv("PATH");
    char buf[PATH_MAX];
    for (const char *p = path ? path : "/usr/bin:/bin"; *p;) {
        const char *e = strchr(p, ':');
        size_t l = e ? (size_t) (e - p) : strlen(p);
        snprintf(buf, sizeof buf, "%.*s/%s", (int) l, p, prog);
        if (!access(buf, X_OK))
            return 1;
        p += l + (e ? 1 : 0);
    }
    return 0;
}

/* sshfs's last words, said the way people understand them */
static const char *explain(const char *err)
{
    if (strstr(err, "REMOTE HOST IDENTIFICATION HAS CHANGED"))
        return _("The server's key has changed since last time. That can be an attack (someone in between). "
                 "Check with whoever runs the server; if it really changed, remove its old line from "
                 "~/.ssh/known_hosts.");
    if (strstr(err, "Host key verification failed"))
        return _("The server's fingerprint wasn't accepted, so nothing was connected.");
    if (strstr(err, "incorrect passphrase") || strstr(err, "bad passphrase"))
        return _("The key's passphrase wasn't accepted.");
    if (strstr(err, "Permission denied"))
        return _("The server didn't let you in: a wrong password, or your key isn't accepted there.");
    if (strstr(err, "Could not resolve hostname"))
        return _("There's no server by that name.");
    if (strstr(err, "Connection refused") || strstr(err, "Connection reset by peer") || strstr(err, "Connection closed"))
        return _("The server refuses: nothing answers ssh on that port.");
    if (strstr(err, "timed out") || strstr(err, "No route to host") || strstr(err, "Network is unreachable"))
        return _("The server doesn't answer.");
    if (strstr(err, "No such file or directory"))
        return _("That folder isn't there on the server.");
    return NULL;
}

/* ---- asking you: millerX's own window (millerx --askpass KIND TITLE TEXT) ------------------------ */
/* 1 and the answer in out; 0 when you cancelled (or there is no window to ask in) */
static int ask_person(const char *kind, const char *title, const char *text, char *out, size_t n)
{
    *out = 0;
    int p[2];
    if (pipe2(p, O_CLOEXEC))
        return 0;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0)
            dup2(nul, 0);
        /* the window is millerX: none of our own switches go along to it */
        static const char *const OURS[] = { "MILLERX_MOUNT_ASKPASS", "MILLERX_MOUNT_SOCK", "MILLERX_MOUNT_KIND",
                                            "MILLERX_MOUNT_WHO", "MILLERX_MOUNT_CANCEL", "MILLERX_MOUNT_RSH_WRAP",
                                            "MILLERX_MOUNT_RSH_ERR", "SSH_ASKPASS", "SSH_ASKPASS_REQUIRE", NULL };
        for (int i = 0; OURS[i]; i++)
            unsetenv(OURS[i]);
        execl(MILLERX_ASKER, MILLERX_ASKER, "--askpass", kind, title, text, (char *) NULL);
        _exit(127);
    }
    close(p[1]);
    size_t len = 0;
    ssize_t r;
    while (pid > 0 && len < n - 1 && (r = read(p[0], out + len, n - 1 - len)) > 0)
        len += (size_t) r;
    out[len] = 0;
    char sink[256];
    while (pid > 0 && read(p[0], sink, sizeof sink) > 0)
        ;
    close(p[0]);
    int st = 0;
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    out[strcspn(out, "\n")] = 0;
    int ok = pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (!ok)
        explicit_bzero(out, n);
    return ok;
}

/* you said Cancel: the parent says so with exit code 5 */
static void mark_cancel(void)
{
    const char *c = getenv("MILLERX_MOUNT_CANCEL");
    if (c && *c) {
        int fd = open(c, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0)
            close(fd);
    }
}

/* the secret from the parent's socket; 1 when it gave one */
static int socket_secret(const char *path, char *out, size_t n)
{
    *out = 0;
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof sa.sun_path)
        return 0;
    memcpy(sa.sun_path, path, strlen(path) + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return 0;
    if (connect(fd, (struct sockaddr *) &sa, sizeof sa) || write(fd, "secret\n", 7) != 7) {
        close(fd);
        return 0;
    }
    size_t len = 0;
    struct pollfd pf = { .fd = fd, .events = POLLIN };
    while (len < n - 1 && poll(&pf, 1, 5000) == 1) {
        ssize_t r = read(fd, out + len, n - 1 - len);
        if (r <= 0)
            break;
        len += (size_t) r;
        if (memchr(out, '\n', len))
            break;
    }
    out[len] = 0;
    close(fd);
    out[strcspn(out, "\n")] = 0;
    return *out != 0;
}

/* ---- askpass: ssh asks us (SSH_ASKPASS), millerX's secret or you answer ---------------------------- */
static int askpass(const char *prompt)
{
    const char *who = getenv("MILLERX_MOUNT_WHO"), *sock = getenv("MILLERX_MOUNT_SOCK"),
               *kind = getenv("MILLERX_MOUNT_KIND");
    char low[2048];
    snprintf(low, sizeof low, "%s", prompt ? prompt : "");
    for (char *c = low; *c; c++)
        *c = (char) tolower((unsigned char) *c);
    /* the key's passphrase only when ssh itself asks for it, in its own words at the very start.
     * The server writes its own questions (keyboard-interactive) and they come here too: one that
     * says "passphrase" mustn't get your key's. Everything else is the server's password */
    int key = prompt && !strncmp(prompt, "Enter passphrase for key '", 26);
    int question = strstr(low, "yes/no") != NULL;
    char ans[1024];
    if (!question && sock && *sock && kind && (!strcmp(kind, "passphrase") ? key : !key)) {
        int ok = socket_secret(sock, ans, sizeof ans);
        if (ok)
            printf("%s\n", ans);
        explicit_bzero(ans, sizeof ans);
        fflush(stdout);
        return ok ? 0 : 1;              /* none: refused before, ssh gives up */
    }
    char text[3000];
    if (question) {                     /* a server seen for the first time: its fingerprint */
        snprintf(text, sizeof text, "%s\n\n%s", prompt,
                 _("The first connection to this server. If you can, compare the fingerprint with the "
                   "server's own (its admin knows it); it is remembered after this, and a change is "
                   "warned about."));
        if (!ask_person("question", _("A new server"), text, ans, sizeof ans)) {
            mark_cancel();
            return 1;
        }
        printf("yes\n");
    } else {
        if (!ask_person("secret", who && *who ? who : _("Connect"), prompt ? prompt : "", ans, sizeof ans)) {
            mark_cancel();
            return 1;
        }
        printf("%s\n", ans);
    }
    explicit_bzero(ans, sizeof ans);
    fflush(stdout);
    return 0;
}

/* ---- mount ---------------------------------------------------------------------------------------- */
/* the folder to open: the mount plus the address's path, if it is there on the server */
static int show(const char *mp, const char *path)
{
    char where[PATH_MAX * 2];
    snprintf(where, sizeof where, "%s%s", mp, *path && strcmp(path, "/") ? path : "");
    struct stat st;
    if (stat(where, &st) || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "%s\n", _("That folder isn't there on the server."));
        return 1;
    }
    printf("%s\n", where);
    return 0;
}

/* ---- smb: the kernel's cifs, mounted by millerx-mount-root (root may mount, nothing else) --------- */
/* pkexec millerx-mount-root …, the password on its stdin (never in argv: ps shows that to everyone) */
static int run_root(char *const *argv, const char *pass, char *err, size_t n)
{
    int in[2], p[2];
    if (pipe2(in, O_CLOEXEC))
        return -1;
    if (pipe2(p, O_CLOEXEC)) {
        close(in[0]);
        close(in[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(p[1], 2);
        int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0)
            dup2(nul, 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(in[0]);
    close(p[1]);
    if (pid > 0) {
        size_t l = strlen(pass);
        ssize_t w1 = write(in[1], pass, l), w2 = write(in[1], "\n", 1);
        (void) w1, (void) w2;           /* it read less: it says why itself */
    }
    close(in[1]);
    size_t len = 0;
    ssize_t r;
    while ((r = read(p[0], err + len, n - 1 - len)) > 0 && len + (size_t) r < n - 1)
        len += (size_t) r;
    err[len] = 0;
    char sink[512];
    while (read(p[0], sink, sizeof sink) > 0)
        ;
    close(p[0]);
    int st = 0;
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    return pid > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int do_mount_smb(const Url *u0, const char *dir)
{
    Url u = *u0;
    char name[400], mp[PATH_MAX + 500];
    smb_name(&u, name, sizeof name);
    snprintf(mp, sizeof mp, "%s/%s", dir, name);
    if (mounted(mp))
        return show(mp, u.path);
    if (!*u.user) {                     /* no user in the address: yours, as Samba expects */
        struct passwd *pw = getpwuid(getuid());
        snprintf(u.user, sizeof u.user, "%s", pw ? pw->pw_name : "guest");
    }
    if (!ok_chars(u.user, "._-")) {
        fprintf(stderr, "%s\n", _("That name has characters an smb address can't have."));
        return 2;
    }
    char port[16];
    snprintf(port, sizeof port, "%d", u.port ? u.port : 445);
    if (access(ROOT_HELPER, X_OK)) {
        fprintf(stderr, _("smb:// needs %s, which isn't installed.\n"), ROOT_HELPER);
        return 3;
    }
    if (mkdir(mp, 0700) && errno != EEXIST) {
        fprintf(stderr, "%s: %s\n", mp, strerror(errno));
        return 3;
    }
    char *argv[] = { (char *) "pkexec", (char *) ROOT_HELPER, (char *) "cifs-mount", u.host, port, u.share, u.user,
                     (char *) (DOMAIN ? DOMAIN : "-"), NULL };
    char pass[1024], err[2048], title[500];
    snprintf(title, sizeof title, "%s@%s", u.user, u.host);
    int given = HAVE_SECRET, wrong = 0;
    if (given)
        snprintf(pass, sizeof pass, "%s", SECRET);
    for (int tries = 0; tries < 3; tries++) {
        if (!given) {
            char line[1400], addr[600];
            smb_address(name, addr, sizeof addr);
            snprintf(line, sizeof line, "%s%s\n%s", wrong ? _("That password wasn't accepted. ") : "",
                     _("The password for the share:"), addr);
            if (!ask_person("secret", title, line, pass, sizeof pass)) {
                rmdir(mp);
                fprintf(stderr, "%s\n", _("Not connected."));
                return 5;
            }
        }
        int rc = run_root(argv, pass, err, sizeof err);
        if (rc == 0 && mounted(mp)) {
            explicit_bzero(pass, sizeof pass);
            return show(mp, u.path);
        }
        if (strstr(err, "ERR denied")) {        /* wrong: millerX's own one is told so; yours, asked again */
            if (given) {
                explicit_bzero(pass, sizeof pass);
                rmdir(mp);
                fprintf(stderr, "%s\n", _("The server didn't accept the password."));
                return 4;
            }
            wrong = 1;
            continue;
        }
        explicit_bzero(pass, sizeof pass);
        rmdir(mp);
        const char *said = rc == 126 || rc == 127 ? _("Not allowed: polkit said no (or pkexec isn't there).")
                         : strstr(err, "ERR noshare") ? _("There's no share by that name on the server.")
                         : strstr(err, "ERR unknown") ? _("There's no server by that name.")
                         : strstr(err, "ERR unreachable") ? _("The server doesn't answer smb (port 445, or the one given).")
                         : strstr(err, "ERR nocifs") ? _("This system's kernel has no smb (cifs) support.")
                         : NULL;
        if (said) {
            fprintf(stderr, "%s\n", said);
        } else {
            char *e = strstr(err, "ERR ");
            e = e ? strchr(e, ':') : NULL;
            fprintf(stderr, "%s\n", e ? e + 2 : _("It couldn't be connected."));
        }
        return 1;
    }
    explicit_bzero(pass, sizeof pass);
    rmdir(mp);
    fprintf(stderr, "%s\n", _("The server didn't accept the password."));
    return 1;
}

/* an ssh key file for -o IdentityFile=: absolute, and nothing sshfs (commas) or ssh's config reader
 * (spaces, quotes, %tokens) would take apart */
static int identity_ok(const char *f)
{
    return f[0] == '/' && strlen(f) < PATH_MAX && !strpbrk(f, ",\n\r \t\"'%\\");
}

static int do_mount(const char *url)
{
    Url u;
    const char *why = NULL;
    if (!url_parse(url, &u, &why)) {
        fprintf(stderr, "%s\n", why);
        return 2;
    }
    if (DOMAIN && !u.smb) {
        fprintf(stderr, "%s\n", _("A domain is only for smb:// addresses."));
        return 2;
    }
    if (IDENTITY && (u.smb || u.rsh)) {
        fprintf(stderr, "%s\n", _("A key file is only for sftp:// addresses."));
        return 2;
    }
    if (SECRET_IS_PASSPHRASE && (u.smb || u.rsh || !HAVE_SECRET)) {
        fprintf(stderr, "%s\n", _("A key's passphrase is only for sftp://, and only with --password-stdin."));
        return 2;
    }
    if (u.smb) {
        char sdir[PATH_MAX];
        if (!net_dir(sdir, sizeof sdir)) {
            fprintf(stderr, "%s\n", _("There's no place for network folders ($XDG_RUNTIME_DIR)."));
            return 3;
        }
        return do_mount_smb(&u, sdir);
    }
    if (!in_path("sshfs")) {
        fprintf(stderr, "%s\n", _("sftp:// needs sshfs, which isn't installed (Slackware: n/sshfs)."));
        return 3;
    }
#ifdef MILLERX_MOUNT_TESTS
    int test_rsh = getenv("MILLERX_MOUNT_RSH_PROG") != NULL;
#else
    int test_rsh = 0;
#endif
    if (u.rsh && !in_path("rsh") && !test_rsh) {
        fprintf(stderr, "%s\n", _("rsh:// needs rsh, which isn't installed (Slackware: n/netkit-rsh)."));
        return 3;
    }
    char dir[PATH_MAX], mp[PATH_MAX + 300], who[400];
    if (!net_dir(dir, sizeof dir)) {
        fprintf(stderr, "%s\n", _("There's no place for network folders ($XDG_RUNTIME_DIR)."));
        return 3;
    }
    who_of(&u, who, sizeof who);
    if (snprintf(mp, sizeof mp, "%s/%s", dir, who) >= (int) sizeof mp) {
        fprintf(stderr, "%s\n", _("That name or server is too long for an address."));
        return 2;
    }
    /* one mount per server, at its root (as GVfs): the address's folder is where to go inside it */
    if (mounted(mp))
        return show(mp, u.path);
    if (mkdir(mp, 0700) && errno != EEXIST) {
        fprintf(stderr, "%s: %s\n", mp, strerror(errno));
        return 3;
    }
    /* ssh's questions come back to us as its SSH_ASKPASS */
    char self[PATH_MAX], remote[1400], port[16];
    ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
    if (sl > 0)
        self[sl] = 0;
    if (sl > 0 && !u.rsh) {
        setenv("SSH_ASKPASS", self, 1);
        setenv("SSH_ASKPASS_REQUIRE", "force", 1);
    }
    char rshcmd[PATH_MAX + 32];
    if (u.rsh) {                        /* sshfs's "ssh" is us; we run rsh (rsh_wrap) */
        if (sl <= 0) {
            rmdir(mp);
            fprintf(stderr, "%s\n", _("It couldn't be connected."));
            return 3;
        }
        setenv("MILLERX_MOUNT_RSH_WRAP", "1", 1);
        snprintf(rshcmd, sizeof rshcmd, "ssh_command=%s", self);
    }
    char rsh_err[PATH_MAX + 420];
    if (snprintf(rsh_err, sizeof rsh_err, "%s/.%s.err", dir, who) >= (int) sizeof rsh_err)
        rsh_err[0] = 0;
    if (u.rsh && !*rsh_err) {
        rmdir(mp);
        fprintf(stderr, "%s\n", _("That name or server is too long for an address."));
        return 2;
    }
    if (u.rsh) {
        unlink(rsh_err);
        setenv("MILLERX_MOUNT_RSH_ERR", rsh_err, 1);
    }
    char cancel[PATH_MAX + 40];
    snprintf(cancel, sizeof cancel, "%s/.cancel-%d", dir, (int) getpid());
    unlink(cancel);
    setenv("MILLERX_MOUNT_ASKPASS", "1", 1);
    setenv("MILLERX_MOUNT_WHO", who, 1);
    setenv("MILLERX_MOUNT_CANCEL", cancel, 1);
    /* the secret millerX gave us: on a socket in our own folder, for our askpass only */
    int lfd = -1, served = 0;
    char sock[PATH_MAX + 40] = "";
    if (HAVE_SECRET && !u.rsh) {
        struct sockaddr_un sa = { .sun_family = AF_UNIX };
        snprintf(sock, sizeof sock, "%s/.sock-%d", dir, (int) getpid());
        if (strlen(sock) >= sizeof sa.sun_path) {
            rmdir(mp);
            fprintf(stderr, "%s\n", _("There's no place for network folders ($XDG_RUNTIME_DIR)."));
            return 3;
        }
        memcpy(sa.sun_path, sock, strlen(sock) + 1);
        unlink(sock);
        lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        mode_t old = umask(077);
        int b = lfd >= 0 ? bind(lfd, (struct sockaddr *) &sa, sizeof sa) : -1;
        umask(old);
        if (b || chmod(sock, 0600) || listen(lfd, 4)) {
            if (lfd >= 0)
                close(lfd);
            unlink(sock);
            rmdir(mp);
            fprintf(stderr, "%s\n", _("It couldn't be connected."));
            return 1;
        }
        setenv("MILLERX_MOUNT_SOCK", sock, 1);
        setenv("MILLERX_MOUNT_KIND", SECRET_IS_PASSPHRASE ? "passphrase" : "password", 1);
    }
    snprintf(remote, sizeof remote, "%s%s%s:/", u.user, *u.user ? "@" : "", u.host);
    char idopt[PATH_MAX + 20];
    char *argv[20];
    int a = 0;
    argv[a++] = (char *) "sshfs";
    argv[a++] = (char *) "-o";
    argv[a++] = (char *) (u.rsh ? "reconnect,idmap=user" : "reconnect,ServerAliveInterval=15,ServerAliveCountMax=3,ConnectTimeout=10,idmap=user");
    if (u.rsh) {
        argv[a++] = (char *) "-o";
        argv[a++] = rshcmd;
    }
    if (IDENTITY) {                     /* checked in main: absolute, nothing that splits it */
        snprintf(idopt, sizeof idopt, "IdentityFile=%s", IDENTITY);
        argv[a++] = (char *) "-o";
        argv[a++] = idopt;
    }
    if (u.port) {
        snprintf(port, sizeof port, "%d", u.port);
        argv[a++] = (char *) "-p";
        argv[a++] = port;
    }
#ifdef MILLERX_MOUNT_TESTS              /* the tests' own ssh config (not yours): only in a test build */
    const char *cfg = getenv("MILLERX_MOUNT_SSH_CONFIG");
    if (cfg && *cfg && !u.rsh) {
        argv[a++] = (char *) "-F";
        argv[a++] = (char *) cfg;
    }
#endif
    argv[a++] = remote;
    argv[a++] = mp;
    argv[a] = NULL;
    char err[8192];
    int rc = run_with(argv, err, sizeof err, lfd, &served);
    if (lfd >= 0) {
        close(lfd);
        unlink(sock);
    }
    int cancelled = !access(cancel, F_OK);
    unlink(cancel);
    if (u.rsh) {                        /* rsh's own words, before sshfs's */
        FILE *ef = fopen(rsh_err, "r");
        if (ef) {
            char said[2048];
            size_t l = fread(said, 1, sizeof said - 1, ef);
            said[l] = 0;
            fclose(ef);
            char both[sizeof err];
            int w = snprintf(both, sizeof both, "%s\n%s", said, err);   /* the end may be cut: only words */
            if (w > 0)
                memcpy(err, both, strlen(both) + 1);
        }
        unlink(rsh_err);
    }
    if (rc == 0 && mounted(mp))
        return show(mp, u.path);
    rmdir(mp);
    if (cancelled) {
        fprintf(stderr, "%s\n", _("Not connected."));
        return 5;
    }
    /* millerX's secret was refused: asked for again (served twice), or asked once and then no entry */
    if (HAVE_SECRET && (served > 1 || (served == 1 && (strstr(err, "Permission denied") ||
                                                       strstr(err, "incorrect passphrase"))))) {
        fprintf(stderr, "%s\n", SECRET_IS_PASSPHRASE ? _("The key's passphrase wasn't accepted.")
                                                     : _("The server didn't accept the password."));
        return 4;
    }
    const char *said = u.rsh ? rsh_explain(err) : explain(err);
    if (said) {
        fprintf(stderr, "%s\n", said);
    } else {
        size_t l = strlen(err);
        while (l && (err[l - 1] == '\n' || err[l - 1] == ' '))
            err[--l] = 0;
        const char *last = strrchr(err, '\n');
        fprintf(stderr, "%s\n", *err ? (last ? last + 1 : err) : _("It couldn't be connected."));
    }
    return 1;
}

/* ---- list, unmount, clean -------------------------------------------------------------------------- */
static int do_list(void)
{
    char dir[PATH_MAX];
    if (!net_dir(dir, sizeof dir))
        return 0;
    size_t dl = strlen(dir);
    FILE *f = setmntent("/proc/self/mounts", "r");
    struct mntent *e;
    while (f && (e = getmntent(f)))
        if (!strncmp(e->mnt_dir, dir, dl) && e->mnt_dir[dl] == '/') {
            /* the folder's name is the address as you'd type it: vlgr, you@host:2222; smb:nas:music */
            const char *nm = e->mnt_dir + dl + 1;
            if (!strncmp(nm, "smb:", 4)) {
                char addr[600];
                smb_address(nm, addr, sizeof addr);
                printf("%s\t%s\n", e->mnt_dir, addr);
            } else if (!strncmp(nm, "rsh:", 4)) {
                printf("%s\trsh://%s/\n", e->mnt_dir, nm + 4);
            } else {
                printf("%s\tsftp://%s/\n", e->mnt_dir, nm);
            }
        }
    if (f)
        endmntent(f);
    return 0;
}

static int unmount_dir(const char *mp)
{
    char err[2048];
    const char *base = strrchr(mp, '/');
    if (base && !strncmp(base + 1, "smb:", 4)) {      /* an smb share: root mounted it, root lets go */
        char *argv[] = { (char *) "pkexec", (char *) ROOT_HELPER, (char *) "cifs-unmount", (char *) base + 1, NULL };
        if (run_root(argv, "", err, sizeof err) != 0) {
            fprintf(stderr, "%s\n", strstr(err, "ERR busy") ? _("Something still uses it (a program, or a terminal open in it). "
                                                                "Close that and try again.")
                                                             : _("It couldn't be let go of."));
            return 1;
        }
        rmdir(mp);
        return 0;
    }
    char *a3[] = { (char *) "fusermount3", (char *) "-u", (char *) mp, NULL };
    char *a2[] = { (char *) "fusermount", (char *) "-u", (char *) mp, NULL };
    int rc = run(in_path("fusermount3") ? a3 : a2, err, sizeof err);
    if (rc != 0) {
        fprintf(stderr, "%s\n", strstr(err, "busy") ? _("Something still uses it (a program, or a terminal open in it). "
                                                          "Close that and try again.")
                                                       : (*err ? err : _("It couldn't be let go of.")));
        return 1;
    }
    rmdir(mp);
    return 0;
}

static int do_unmount(const char *what)
{
    char dir[PATH_MAX], mp[PATH_MAX + 300];
    if (!net_dir(dir, sizeof dir))
        return 1;
    if (!strncmp(what, "sftp://", 7) || !strncmp(what, "smb://", 6) || !strncmp(what, "rsh://", 6)) {
        Url u;
        const char *why;
        char who[400];
        if (!url_parse(what, &u, &why)) {
            fprintf(stderr, "%s\n", why);
            return 2;
        }
        if (u.smb)
            smb_name(&u, who, sizeof who);
        else
            who_of(&u, who, sizeof who);
        if (snprintf(mp, sizeof mp, "%s/%s", dir, who) >= (int) sizeof mp) {
            fprintf(stderr, "%s\n", _("That isn't a network folder of millerx-mount."));
            return 2;
        }
    } else {
        char real[PATH_MAX];
        snprintf(mp, sizeof mp, "%s", realpath(what, real) ? real : what);
    }
    size_t dl = strlen(dir);
    if (strncmp(mp, dir, dl) || mp[dl] != '/' || !mounted(mp)) {    /* only ours */
        fprintf(stderr, "%s\n", _("That isn't a network folder of millerx-mount."));
        return 2;
    }
    return unmount_dir(mp);
}

static int do_clean(void)
{
    char dir[PATH_MAX];
    if (!net_dir(dir, sizeof dir))
        return 0;
    FILE *f = setmntent("/proc/self/mounts", "r");
    struct mntent *e;
    size_t dl = strlen(dir);
    while (f && (e = getmntent(f))) {   /* a dead connection: let go, lazily */
        struct stat st;
        if (!strncmp(e->mnt_dir, dir, dl) && e->mnt_dir[dl] == '/' && stat(e->mnt_dir, &st) && errno == ENOTCONN) {
            char err[1024];
            char *a[] = { (char *) (in_path("fusermount3") ? "fusermount3" : "fusermount"), (char *) "-uz", e->mnt_dir, NULL };
            run(a, err, sizeof err);
        }
    }
    if (f)
        endmntent(f);
    char cmd[PATH_MAX];                 /* empty folders left behind: gone (rmdir never takes a full one) */
    DIR *d = opendir(dir);
    struct dirent *de;
    while (d && (de = readdir(d))) {
        if (de->d_name[0] == '.')
            continue;
        snprintf(cmd, sizeof cmd, "%s/%s", dir, de->d_name);
        if (!mounted(cmd))
            rmdir(cmd);
    }
    if (d)
        closedir(d);
    return 0;
}

static int usage(void)
{
    fprintf(stderr, "%s", _("usage: millerx-mount [--password-stdin] [--secret-is-passphrase] [--identity FILE] [--domain DOMAIN] ADDRESS\n"
                            "       ADDRESS: sftp://[user@]host[:port][/folder] | smb://[user@]host[:port]/share[/folder]\n"
                            "                rsh://[user@]host[/folder]   (no encryption: for networks you trust)\n"
                            "       millerx-mount --list | --unmount FOLDER|ADDRESS | --clean\n"));
    return 2;
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
#ifdef ENABLE_NLS
    bindtextdomain(GETTEXT_PACKAGE, LOCALEDIR);
    bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
    textdomain(GETTEXT_PACKAGE);
#endif
    if (getenv("MILLERX_MOUNT_RSH_WRAP"))   /* sshfs runs us as its ssh: rsh instead */
        return rsh_wrap(argc, argv);
    if (getenv("MILLERX_MOUNT_ASKPASS"))    /* ssh asks us back */
        return askpass(argc > 1 ? argv[1] : "");
    if (argc == 2 && !strcmp(argv[1], "--list"))
        return do_list();
    if (argc == 2 && !strcmp(argv[1], "--clean"))
        return do_clean();
    if (argc == 3 && !strcmp(argv[1], "--unmount"))
        return do_unmount(argv[2]);
    int i = 1, pw_stdin = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--password-stdin")) {
            pw_stdin = 1;
        } else if (!strcmp(argv[i], "--secret-is-passphrase")) {
            SECRET_IS_PASSPHRASE = 1;
        } else if (!strcmp(argv[i], "--identity") && i + 1 < argc) {
            IDENTITY = argv[++i];
            if (!identity_ok(IDENTITY)) {
                fprintf(stderr, "%s\n", _("The key file needs its whole path (from /), without commas, spaces, quotes or %."));
                return 2;
            }
        } else if (!strcmp(argv[i], "--domain") && i + 1 < argc) {
            DOMAIN = argv[++i];
            if (!ok_chars(DOMAIN, "._-") || strlen(DOMAIN) > 64) {
                fprintf(stderr, "%s\n", _("That domain has characters a domain can't have."));
                return 2;
            }
        } else {
            return usage();
        }
    }
    if (i != argc - 1)
        return usage();
    if (pw_stdin) {                     /* one line: the password (or the key's passphrase) */
        if (!fgets(SECRET, sizeof SECRET, stdin))
            SECRET[0] = 0;
        SECRET[strcspn(SECRET, "\r\n")] = 0;
        HAVE_SECRET = SECRET[0] != 0;
    }
    int rc = do_mount(argv[i]);
    explicit_bzero(SECRET, sizeof SECRET);
    return rc;
}
