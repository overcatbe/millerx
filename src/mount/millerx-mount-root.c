/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* millerx-mount-root: smb shares for millerx-mount. The kernel's own cifs client, mounted as root
 * because only root may; everything else stays yours. The only part of millerX that runs as root.
 *
 *   millerx-mount-root cifs-mount HOST PORT SHARE USER DOMAIN   the password on stdin (one line),
 *                                                                never in argv; DOMAIN "-": none
 *   millerx-mount-root cifs-unmount NAME                         NAME: smb:HOST[:PORT]:SHARE, as
 *                                                                cifs-mount made it
 *
 * Who asked: PKEXEC_UID (pkexec sets it; nothing from the caller's environment is trusted). The
 * mount goes only into /run/user/UID/millerx/net/smb:HOST[:PORT]:SHARE, a folder of that user's. That
 * path is the user's own, so it could be swapped for a link (to /etc …) between a check and the
 * mount: so no path is handed on. Every step of it is opened without following links and checked
 * (root's /run/user, then the user's folders), and the mount goes onto the opened folder itself
 * (/proc/self/fd/N), which can't be swapped any more. Unmounting: the same walk, and only a folder
 * that really is an smb mount is let go of.
 *
 * The share: owned by the user (uid, gid, files 0600, folders 0700), nosuid, nodev. polkit:
 * org.mix.millerx.mount-smb (an active session, no password: like a stick through udisks).
 * Errors: one line "ERR kind: …" on stderr (denied, noshare, unknown, unreachable, nocifs, busy,
 * other); exit 0 done, 1 it failed, 2 not something this may do. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <unistd.h>

#define CIFS_MAGIC 0xFF534D42u
#define SMB2_MAGIC 0xFE534D42u

static int chars_ok(const char *s, const char *extra, size_t max)
{
    if (!*s || strlen(s) > max || *s == '-' || *s == '.')
        return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char) *s) && !strchr(extra, *s))
            return 0;
    return 1;
}

/* the user who asked, from pkexec; -1 when not run through it */
static uid_t caller(void)
{
    const char *u = getenv("PKEXEC_UID");
    if (!u || !*u || strlen(u) > 9 || getuid() != 0)
        return (uid_t) -1;
    for (const char *c = u; *c; c++)
        if (!isdigit((unsigned char) *c))
            return (uid_t) -1;
    uid_t id = (uid_t) atol(u);
    return id == 0 ? (uid_t) -1 : id;   /* root mounts its own shares itself */
}

/* /run/user/UID/millerx/net/NAME opened step by step, no links, each folder the user's: its fd, or -1.
 * name NULL: the net folder itself */
static int open_place(uid_t uid, const char *name)
{
    char id[16];
    snprintf(id, sizeof id, "%u", (unsigned) uid);
    int fd = open("/run/user", O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || st.st_uid != 0) {
        if (fd >= 0)
            close(fd);
        return -1;
    }
    const char *step[] = { id, "millerx", "net", name };
    for (int i = 0; i < (name ? 4 : 3); i++) {
        int next = openat(fd, step[i], O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd);
        fd = next;
        if (fd < 0 || fstat(fd, &st) || !S_ISDIR(st.st_mode) || st.st_uid != uid) {
            if (fd >= 0)
                close(fd);
            return -1;
        }
    }
    return fd;
}

/* the folder's name: smb:HOST:SHARE, smb:HOST:PORT:SHARE when it isn't 445 */
static void place_name(const char *host, int port, const char *share, char *out, size_t n)
{
    if (port && port != 445)
        snprintf(out, n, "smb:%s:%d:%s", host, port, share);
    else
        snprintf(out, n, "smb:%s:%s", host, share);
}

static int cifs_mount(int argc, char **argv)
{
    if (argc != 7) {
        fprintf(stderr, "use: millerx-mount-root cifs-mount HOST PORT SHARE USER DOMAIN  (password on stdin; DOMAIN - for none)\n");
        return 2;
    }
    const char *host = argv[2], *ports = argv[3], *share = argv[4], *user = argv[5], *domain = argv[6];
    uid_t uid = caller();
    int port = atoi(ports);
    int no_domain = !strcmp(domain, "-");
    if (uid == (uid_t) -1 || !chars_ok(host, ".-", 253) || !chars_ok(ports, "", 5) ||
        strspn(ports, "0123456789") != strlen(ports) || port < 1 || port > 65535 ||   /* "12ab" isn't 12 */
        !chars_ok(share, "._-$ ", 80) || !chars_ok(user, "._-", 64) ||
        (!no_domain && !chars_ok(domain, "._-", 64))) {
        fprintf(stderr, "ERR other: not a share this may mount\n");
        return 2;
    }
    struct passwd *pw = getpwuid(uid);
    if (!pw) {
        fprintf(stderr, "ERR other: no such user\n");
        return 2;
    }
    char pass[512] = "";
    if (!fgets(pass, sizeof pass, stdin))
        pass[0] = 0;
    pass[strcspn(pass, "\n")] = 0;
    /* the address: the kernel doesn't look names up itself */
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *ai = NULL;
    char ip[INET6_ADDRSTRLEN] = "";
    if (getaddrinfo(host, NULL, &hints, &ai) || !ai) {
        explicit_bzero(pass, sizeof pass);
        fprintf(stderr, "ERR unknown: no such server\n");
        return 1;
    }
    if (ai->ai_family == AF_INET6)
        inet_ntop(AF_INET6, &((struct sockaddr_in6 *) ai->ai_addr)->sin6_addr, ip, sizeof ip);
    else
        inet_ntop(AF_INET, &((struct sockaddr_in *) ai->ai_addr)->sin_addr, ip, sizeof ip);
    freeaddrinfo(ai);
    char name[400];
    place_name(host, port, share, name, sizeof name);
    int fd = open_place(uid, name);
    if (fd < 0) {
        explicit_bzero(pass, sizeof pass);
        fprintf(stderr, "ERR other: the folder for it isn't right\n");
        return 2;
    }
    /* a comma ends an option: in the password it is written twice */
    char epass[1100];
    size_t o = 0;
    for (const char *c = pass; *c && o + 3 < sizeof epass; c++) {
        if (*c == ',')
            epass[o++] = ',';
        epass[o++] = *c;
    }
    epass[o] = 0;
    explicit_bzero(pass, sizeof pass);
    char opts[2100], src[400], target[64], dom[80] = "";
    if (!no_domain)
        snprintf(dom, sizeof dom, ",domain=%s", domain);
    /* noserverino: the client numbers the files itself. Some servers (the FRITZ!Box) hand out inode
     * numbers that don't stay put, and opening a file then fails with "Stale file handle". */
    snprintf(opts, sizeof opts,
             "ip=%s,port=%d,username=%s,password=%s,uid=%u,gid=%u,forceuid,forcegid,file_mode=0600,"
             "dir_mode=0700,iocharset=utf8,echo_interval=15,noserverino%s",
             ip, port, user, epass, (unsigned) uid, (unsigned) pw->pw_gid, dom);
    explicit_bzero(epass, sizeof epass);
    snprintf(src, sizeof src, "//%s/%s", host, share);
    snprintf(target, sizeof target, "/proc/self/fd/%d", fd);
    int r = mount(src, target, "cifs", MS_NOSUID | MS_NODEV, opts);
    int e = errno;
    explicit_bzero(opts, sizeof opts);
    close(fd);
    if (r == 0)
        return 0;
    const char *kind = e == EACCES || e == EPERM || e == EKEYREJECTED || e == EKEYEXPIRED ? "denied"
                     : e == ENOENT || e == ENXIO ? "noshare"
                     : e == EHOSTUNREACH || e == ENETUNREACH || e == ECONNREFUSED || e == ETIMEDOUT ||
                       e == EHOSTDOWN || e == ECONNRESET ? "unreachable"
                     : e == ENODEV ? "nocifs" : "other";
    fprintf(stderr, "ERR %s: %s\n", kind, strerror(e));
    return 1;
}

static int cifs_unmount(int argc, char **argv)
{
    uid_t uid = caller();
    if (argc != 3 || uid == (uid_t) -1 || strncmp(argv[2], "smb:", 4) || !chars_ok(argv[2] + 4, ".-:_$ ", 350)) {
        fprintf(stderr, "ERR other: not a share this may let go of\n");
        return 2;
    }
    /* the net folder held (checked, no links), the share looked at through it; then let go of by
     * its name from there: an fd on the share itself would keep it busy */
    int net = open_place(uid, NULL), fd = net < 0 ? -1 : openat(net, argv[2], O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct statfs sf;
    struct stat st;
    int ok = fd >= 0 && !fstatfs(fd, &sf) && !fstat(fd, &st) && st.st_uid == uid &&
             ((unsigned) sf.f_type == CIFS_MAGIC || (unsigned) sf.f_type == SMB2_MAGIC);
    if (fd >= 0)
        close(fd);
    if (!ok || fchdir(net)) {
        if (net >= 0)
            close(net);
        fprintf(stderr, "ERR other: that isn't an smb share\n");
        return 2;
    }
    close(net);
    int r = umount2(argv[2], UMOUNT_NOFOLLOW);   /* from inside the net folder: no path to swap */
    int e = errno;
    if (r == 0)
        return 0;
    fprintf(stderr, "ERR %s: %s\n", e == EBUSY ? "busy" : "other", strerror(e));
    return 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "cifs-mount"))
        return cifs_mount(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "cifs-unmount"))
        return cifs_unmount(argc, argv);
    fprintf(stderr, "use: millerx-mount-root cifs-mount HOST PORT SHARE USER DOMAIN  (password on stdin)\n"
                    "     millerx-mount-root cifs-unmount smb:HOST[:PORT]:SHARE\n"
                    "(only through pkexec, for millerx-mount)\n");
    return 2;
}
