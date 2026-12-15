/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 overcatbe */
/* millerX: a small Miller-column file browser (GTK 3, GIO).
 *
 * Columns of folders from / to the current folder, a preview of the selection on the right.
 * Open, open with, terminal here, copy/cut/paste (Thunar-compatible clipboard), rename,
 * trash, delete, new folder, drag & drop, bookmarks, drives. Columns follow changes on disk.
 */
#ifndef MILLERX_H
#define MILLERX_H

#include <gtk/gtk.h>
#include <sys/stat.h>

/* translations: _() for a text, N_() where it is only listed (translated where it is shown),
 * ngettext() for "1 item" / "3 items". Without them (no msgfmt at build time) English only. */
#ifdef ENABLE_NLS
#include <glib/gi18n.h>
#else
#define _(s) (s)
#define N_(s) (s)
#define ngettext(one, many, n) ((n) == 1 ? (one) : (many))
#endif

#ifndef MILLERX_VERSION
#define MILLERX_VERSION "0.7"
#endif

enum { THUMBS_ALWAYS, THUMBS_LOCAL, THUMBS_NEVER };
enum { DETECT_NAME, DETECT_CONTENT };
/* Clicks and drags (Settings → Unleash): Classic, right-click selects (default, also the
 * touch-screen way); Unleashed, right-click and drag only hold, a folder opens under a drag */
enum { CLICKS_CLASSIC, CLICKS_UNLEASHED };   /* Recognise files: by name (default) / by content, when you open a file */
enum { TSIZE_SMALL, TSIZE_MEDIUM, TSIZE_LARGE, TSIZE_TINY };  /* gallery tiles: about 100, 200, 400, 64 px */
#define COL_DEFAULT 230      /* the start width of a column, unless set in Settings */
#define COL_MIN 120
#define COL_MAX 1200
#define PREVIEW_DEFAULT 340
#define TEXT_PREVIEW_BYTES 8192
#define ARCHIVE_LIST_MAX 300

#define ATTRS "standard::name,standard::display-name,standard::type,standard::icon," \
              "standard::is-hidden,standard::is-backup,standard::size,standard::is-symlink," \
              "standard::content-type,time::modified,unix::mode,trash::deletion-date"

/* list store columns */
GIcon *link_icon(GIcon *icon);
GIcon *dead_link_icon(GIcon *icon);   /* a link to nothing: a warning emblem instead of the arrow */
enum { C_ICON, C_NAME, C_ISDIR, C_FILE, C_SORT, C_MTIME, C_SIZE, C_EXT, C_LINK, C_GIT, C_DEAD, C_N };
enum { GIT_CLEAN, GIT_NEW, GIT_CHANGED };   /* C_GIT: a name's colour (git.c) */

/* ---- settings (settings.c) --------------------------------------------- */
typedef struct {
    char *divider_color;    /* "auto" or a colour GdkRGBA can parse */
    int divider_width;      /* 1-12 */
    gboolean fade;          /* divider_style = fade | solid */
    int preview_width;      /* 200-900 */
    gboolean folders_first;
    gboolean show_hidden;   /* at start */
    gboolean gallery_names; /* a line with the name under each thumbnail */
    gboolean folder_details; /* folders show their files as a list with details, not a gallery (the bar on
                              * top of a folder's preview, Settings → Look: random_guy, LQ) */
    char *highlight;        /* selection colour: "auto" (the theme's) or #rrggbb */
    int cache_max_mb;       /* thumbnail cache: shrink to this, least used first */
    int cache_days;         /* forget thumbnails unused this long */
    gboolean cache_auto;    /* clean once a day when millerX starts */
    int column_width;       /* start width of folder columns, 120-600 */
    int thumbs;             /* gallery thumbnails: THUMBS_ALWAYS, _LOCAL (not on network folders), _NEVER */
    int sizes;              /* a folder's size counted by itself: the same three (else a Count button) */
    int detect;             /* DETECT_NAME (default, like other file managers) or DETECT_CONTENT */
    gboolean trust_system;  /* root's own programs (owned by root, only root can change them) run unasked */
    gboolean ask_programs;  /* a program, script or launcher asks before it runs (default; trust.c) */
    gboolean use_ffmpeg;    /* optional helpers, when installed: switched off here */
    gboolean use_pdftoppm;
    gboolean use_pkexec;    /* off: no "Open as root" anywhere */
    gboolean use_blender;   /* blender-thumbnailer: the picture saved inside .blend files */
    gboolean git_colours;   /* … and file names coloured by their Git state (off by default) */
    gboolean use_git;       /* Git actions in the right-click menu, inside a repository (off by default) */
    gboolean automount;     /* a stick plugged in mounts itself and opens a window (off: a notice says what came) */
    int clicks;             /* CLICKS_CLASSIC (default), CLICKS_UNLEASHED */
    gboolean update_notice; /* "millerX was updated · Restart now" (on by default) */
    int thumb_size;         /* TSIZE_TINY, _SMALL, _MEDIUM, _LARGE */
    char *language;         /* "system", "en" or "own:NAME": read once at start */
    char *compare;          /* what compares two files: "auto" (meld, kdiff3, kompare, diffuse) or a command */
    gboolean trash_button;  /* a trash button in the toolbar (on by default: brobr, LQ) */
    gboolean trash_bookmark; /* the trash as the bookmarks menu's last line (on by default) */
    gboolean trash_cat;     /* the trash's icon: a cat (asleep: empty, being sick: full; the default) or the bin */
} Look;

extern Look LOOK;

void look_load(void);
char *look_language(void);             /* the [look] language setting, before GTK starts */
char *own_languages_dir(void);         /* ~/.local/share/millerx/languages: people's own NAME.po / NAME.mo */
GPtrArray *own_languages_list(void);   /* the NAMEs found there, sorted */
char *own_language_prepare(const char *name);   /* a folder to bind the text domain to, or NULL */
char *own_language_add(const char *path, char **err);   /* checked and copied there: its NAME */
gboolean mo_check(const guchar *data, gsize size, char **why);   /* a .mo safe for printf? (mocheck.c) */
gboolean mo_check_file(const char *path, char **why);
extern char *LANGUAGE_AT_START;        /* the language this run started with */
char **child_envp(void);               /* our environment, LANGUAGE as the session had it */
GAppLaunchContext *child_launch_context(void);
void app_restart(GtkApplication *app); /* same windows again in a new process (new language) */
gboolean look_save(GError **err);

/* where the last closed window was ([window] in millerx.conf); x/y only on X11 */
typedef struct {
    int x, y, w, h;
    gboolean has_pos, has_size, max;
} Geom;
void geom_load(Geom *g);
void geom_save(const Geom *g);
char *sort_key(const char *name, gboolean isdir);
void divider_rgba(GtkWidget *w, GdkRGBA *out);
int divider_hit_width(void);

typedef void (*DragFn)(double dx, gpointer data);
typedef void (*PlainFn)(gpointer data);
GtkWidget *divider_new(DragFn drag, PlainFn reset, PlainFn done, gpointer data, gboolean line);

/* ---- helpers (util.c) ---------------------------------------------------- */
char *file_path(GFile *f);                       /* path, or uri for non-local files */
gboolean is_dir(GFile *f, gboolean follow);
gboolean device_of(GFile *f, dev_t *dev);
GFile *unique_child(GFile *folder, const char *name);
gboolean file_taken(GFile *f);                  /* something has that name, a link to nothing too */
GFile *free_child(GFile *folder, const char *name);   /* "name", else "name (2)" … (job.c; folders) */
gboolean delete_tree(GFile *f, GCancellable *cancel, GError **err);
char *format_size_full(guint64 n);              /* "1.2 MB (1 234 567 bytes)" */
char *format_bytes_exact(guint64 n);            /* "1 234 567 bytes" */
gboolean is_archive_type(const char *ct);
/* the gate: g_file_query_info, with the type corrected by the content when Recognise files says so */
GFileInfo *mx_query_info(GFile *f, const char *attrs, GFileQueryInfoFlags flags, GCancellable *cancel, GError **err);
GtkWidget *menu_item_new(const char *label, GIcon *gicon, const char *icon_name);
gpointer obj_copy(gconstpointer src, gpointer data);   /* GCopyFunc for g_list_copy_deep */

/* ---- window (window.c) --------------------------------------------------- */
/* ---- per-folder sorting (sorting.c) ------------------------------------------------ */
typedef enum { SORT_NAME, SORT_DATE, SORT_SIZE, SORT_TYPE } SortBy;
typedef struct {
    SortBy by;
    gboolean reverse;       /* against the natural direction (date/size: newest/largest first) */
    gboolean details;       /* the preview shows folders as a list with details (all of them: LOOK.folder_details) */
} FolderSort;
void sorting_load(void);
gboolean sorting_get(const char *path, FolderSort *out);     /* TRUE: the folder has its own */
void sorting_set(const char *path, SortBy by, gboolean reverse);
void sorting_clear(const char *path);
GList *sorting_paths(void);                                  /* new strings, sorted */
char *sorting_own_text(FolderSort s);   /* "sorted by size, largest first", "" when by name */

/* trust.c: programs you trusted run without the question while they are the same file */
enum { TRUST_NO, TRUST_YES, TRUST_CHANGED };
int trust_check(const char *path);          /* TRUST_CHANGED: trusted, but it isn't the same file now */
gboolean trust_add(const char *path);
void trust_remove(const char *path);
GList *trust_paths(void);                   /* new strings, sorted */
gboolean trust_is_system(const char *path);  /* root's: owned by root, only root can change it or its folders */
void settings_trust_changed(void);          /* an open Settings window shows the new Trusted list */
void settings_view_changed(void);           /* … and Gallery | Details, set on a folder's bar */
char *sorting_describe(FolderSort s);
char *sorting_ext(const char *name);
int sorting_compare(FolderSort s, gboolean da, gboolean db, const char *ka, const char *kb,
                    gint64 ma, gint64 mb, guint64 sa, guint64 sb, const char *ea, const char *eb);

typedef struct Win Win;
typedef struct Column Column;
typedef struct Preview Preview;
typedef struct Search Search;

struct Column {
    int ref;
    Win *win;
    GFile *gfile;
    GPtrArray *chain;          /* names still to select, one per column, when opening a path */
    char *pending_select;      /* select this name as soon as it shows up */
    gboolean loaded, closed;
    gboolean right_down;       /* a right press that may still become a drag (the menu comes on release) */
    double right_x, right_y;   /* where it was pressed */
    /* Clicks and drags: Unleashed: acting on a folder without selecting (and so opening) it */
    GtkTreeRowReference *held; /* right-clicked or dragged without being selected: underlined */
    gboolean left_wait;        /* a left press on an unselected row: a click selects on release, a drag doesn't */
    GList *left_prev;          /* the selection before that press (GtkTreeRowReference), back after a drag */
    GtkTreeRowReference *left_row; /* the row that press was on: what a drag from it carries */
    gboolean added_early;      /* a change on disk added a row while the folder was still being read */
    GtkListStore *store;
    GtkWidget *view, *scroller, *frame, *divider;
    GFileMonitor *monitor;
    GPtrArray *tmons;          /* the trash column: one monitor per trash folder's files/ */
    GCancellable *cancel;
    int width;
    double drag_start;         /* width when a divider drag started, < 0 = not dragging */
    GString *typed;
    gint64 typed_at;
    FolderSort sort;           /* this folder's own order, if custom */
    gboolean custom;
    GtkWidget *sortbar, *sortlabel;
    gboolean computer;         /* the Computer column: disks, removable media, network */
    gboolean trash;            /* the trash or a folder in it: put back, delete for good */
    gboolean trash_root;       /* trash:/// itself: its dates are deletion dates, its own sort button */
    GPtrArray *objs;           /* its GMounts / GVolumes, by row (C_SIZE) */
    guint git_timer;           /* Git colours (git.c): a refresh waiting, */
    gboolean git_busy, git_again;   /* git status running, and asked again meanwhile */
    GFileMonitor *git_index;   /* the repository's .git/index: a commit changes the colours */
};

struct Preview {
    Win *win;
    GtkWidget *outer;                /* scrolls the whole pane when the window is shorter than it */
    GtkWidget *box, *image, *icon, *text, *text_scroll, *title, *details;
    GtkWidget *grid_scroll, *grid;   /* a folder's contents as thumbnails, under its details */
    GtkWidget *list_scroll, *list;   /* … or as a list with details (the folder's view: Details) */
    GtkWidget *viewsw, *view_gal, *view_det, *view_note, *view_x;   /* a folder's bar on top: Gallery |
                                                            * Details for all folders, what it has of its own, ✕ */
    gboolean view_quiet;             /* the toggle set from here: not a click */
    GtkListStore *lstore;
    GtkWidget *header, *sep;         /* icon left + name and details right; a line under it */
    GtkWidget *image_scroll;         /* the picture's area: takes the room left, never grows the window */
    char *image_path;                /* picture or PDF shown now, NULL if none */
    int image_kind;                  /* MEDIA_*: how the picture for image_path is made */
    int image_w, image_h;            /* the area size it was drawn for */
    guint image_timer, resize_timer;
    int grid_w;                      /* pane width the thumbnails were made for */
    int cols, tile;                  /* tiles per row, tile size in px */
    GThreadPool *pool;               /* makes the tiles' pictures */
    gint vis_lo, vis_hi;             /* tile indexes on screen + one page ahead (read by the workers) */
    guint vis_idle, add_idle;
    GPtrArray *pending;              /* folder entries still to become tiles */
    guint pending_pos;
    char *pending_dir;
    guint grid_timer;
    gboolean grid_icons;       /* this grid shows plain icons (thumbnails off here) */
    guint grid_token;          /* the grid's own: reloading it must not stop the size count */
    GFileMonitor *grid_monitor;
    guint grid_refresh;
    GtkWidget *dir_size_l, *dir_count_l;   /* the shown folder's Size and Items rows (refs) */
    guint sizes_gen;                 /* only the newest count may write the rows */
    gint sizes_stop;                 /* Stop pressed: the count with this number ends, its result stays */
    gboolean header_narrow;          /* icon above the details (narrow pane) instead of beside */
    guint header_idle;
    char *drag_path;                 /* thumbnail pressed with button 1, until it drags or lets go */
    GList *drag_files;               /* GFile*: what a running drag carries */
    int press_x, press_y;
    gboolean press_keep;             /* the press kept a multi-selection (for dragging it) */
    guint token;
    int width;
    GFile *current;
};

struct Win {
    int ref;
    gboolean dead;
    GtkWidget *root_mi, *root_sep;   /* "Open this folder as root…" in the main menu */
    Geom geom;              /* its normal (unmaximized) place and size, kept up to date */
    Geom geom_prev;         /* the one before: maximizing may report the big size first */
    GtkApplication *app;
    GtkWidget *window, *location, *colbox, *hscroll, *pane_divider;
    GtkWidget *statusbar, *progress, *cancel_btn;
    GtkWidget *bm_menu;
    GtkWidget *bm_button;      /* Ctrl+B opens its menu */
    GtkWidget *trash_button;   /* the toolbar's trash (Settings → Trash): its icon follows the trash */
    GtkWidget *hidden_mi;      /* ☰ → Show hidden files, kept in step with Ctrl+H */
    Preview *preview;
    GList *columns;            /* Column*, left to right */
    Column *focused;
    gboolean folded;           /* F9: the columns left of the focused one folded into a strip */
    GtkWidget *fold_strip;     /* that strip, in front of the columns ("‹ 5 folders"); a click unfolds */
    GtkWidget *fold_button;    /* the toolbar's toggle for the same, beside Menu */
    gboolean fold_quiet;       /* setting the toggle ourselves: no "toggled" back */
    gboolean show_hidden;
    gboolean resizing;
    double pv_start;
    GHashTable *col_widths;    /* folder uri -> width the user dragged it to (this session) */
    GList *clip;               /* GFile* while we own the clipboard */
    gboolean clip_cut;
    GList *jobs;
    GVolumeMonitor *volumes;
    GtkWidget *notices;        /* the notice bars (win_notice), above the columns */
    Search *search;            /* Ctrl+F: its bar and result list, hidden when not searching */
};

Win *win_new(GtkApplication *app, GFile *start);
Win *win_ref(Win *w);
void win_unref(Win *w);
void win_status(Win *w, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
/* a bar above the columns with up to two buttons and a ✕; the same id replaces the old one.
 * fn gets the button (1, 2); data is freed with destroy when the bar goes. */
typedef void (*NoticeFn)(Win *w, int button, gpointer data);
void win_notice(Win *w, const char *id, const char *text, const char *b1, const char *b2, NoticeFn fn,
                gpointer data, GDestroyNotify destroy);
void win_notice_close(Win *w, const char *id);
void app_watch_update(GtkApplication *app);     /* our program file replaced: offer a restart */
void win_error(Win *w, const char *title, const char *text);
void win_error_root(Win *w, const char *title, const char *text, GFile *folder);
void win_open_as_root(Win *w, GFile *folder);
gboolean is_root(void);
gboolean win_confirm(Win *w, const char *title, const char *text, const char *ok);
/* /bin/sh -c script in a terminal, in dir, with args as $0 $1 …; 0 when no terminal was found */
gboolean win_terminal_run(Win *w, const char *dir, const char *script, const char *const *args);
/* git.c: the "Git" submenu of the right-click menu (switched on in Settings, inside a repository) */
void git_menu_add(GtkWidget *menu, Win *w, GList *files, GFile *folder);
void git_colours_schedule(Column *c);       /* soon: ask git for this column's colours */
void git_colours_stop(Column *c);           /* the column closes, or the colours were switched off */
char *win_ask_name(Win *w, const char *title, const char *initial, gboolean select_stem);
void win_open_path(Win *w, GFile *f);
void win_chain_finished(Win *w);
Column *win_last_column(Win *w);
void win_fold_follow(Win *w);   /* folded: the focused column moved, the fold follows it */
void win_column_selected(Win *w, Column *c);
void win_column_status(Win *w, Column *c);   /* just the status line's count */
void win_focus_next(Win *w, Column *c);
void win_focus_prev(Win *w, Column *c);
gboolean win_scroll_end(gpointer w);
void win_reload_all(Win *w);
GFile *win_current_folder(Win *w);
GdkModifierType win_pointer_mask(Win *w);
void win_look_changed(Win *w, gboolean resort);
void app_sorting_changed(GtkApplication *app, const char *path);
void app_view_changed(GtkApplication *app);  /* the view all folders have: every preview of a folder again */
void win_context_menu(Win *w, Column *c, GdkEventButton *ev);
void win_file_menu(Win *w, GList *files, GdkEventButton *ev, GtkWidget *attach);
GtkWidget *win_held_menu(Win *w, Column *c, GFile *f, GdkEventButton *ev);
void win_rename_file(Win *w, GFile *f);
void win_open_default(Win *w, GFile *f);
void win_trash(Win *w, GList *files);
void win_delete_forever(Win *w, GList *files);
void win_new_folder(Win *w, Column *c);
void win_new_file(Win *w, Column *c);
void win_rename(Win *w, Column *c);
void win_clip_set(Win *w, GList *files, gboolean cut);
void win_paste_into(Win *w, GFile *folder);
void win_toggle_hidden(Win *w);
void app_apply_look(GtkApplication *app, const Look *nl);

/* ---- column (column.c) ----------------------------------------------------- */
Column *column_new(Win *w, GFile *gfile, GPtrArray *chain);
void column_apply_sort(Column *c);
void column_ref(Column *c);
void column_unref(Column *c);
void column_close(Column *c);
void column_continue_chain(Column *c);
GList *column_selected_files(Column *c);      /* new list of refs; free with g_list_free_full(.., g_object_unref) */
gboolean column_selected_single(Column *c, GFile **f, gboolean *isdir);
int column_n_selected(Column *c);
void column_select_iter(Column *c, GtkTreeIter *it);
gboolean column_select_name(Column *c, const char *name);
void column_add_file(Column *c, GFile *f);
void column_remove_file(Column *c, GFile *f);
void column_set_width(Column *c, int w);
void column_mark_files(Column *c, GList *files);   /* select rows quietly (the gallery's picks) */

/* ---- preview (preview.c) --------------------------------------------------- */
Preview *preview_new(Win *w);
void preview_free(Preview *p);
void preview_stop(Preview *p);              /* the window closed: no more timers or watching */
void preview_clear(Preview *p);
void preview_show_file(Preview *p, GFile *f);
gboolean preview_resort(Preview *p);     /* only the folder's gallery or list again (its order changed) */
void preview_show_many(Preview *p, GList *files);
GtkWidget *disk_bar(double used);
char *blender_thumbnailer(void);   /* PATH, /opt/blender, newest /opt/blender-*; NULL if none */
void preview_show_disk(Preview *p, const char *name, GIcon *icon, GFile *root, const char *where,
                       const char *device, const char *fs, const char *note);

/* Everything inside root, root itself not: fn for each item (a folder after what is in it, or
 * before when it can't be entered as it is),
 * fail for what can't be read or entered. Never follows a link, never enters another disk mounted
 * inside. path: "root's name/sub/item", for messages. Runs on any thread. */
typedef void (*TreeFn)(int dfd, const char *name, const char *path, const struct stat *st, gpointer data);
typedef void (*TreeFail)(const char *path, int err, gpointer data);
void tree_walk(const char *root, TreeFn fn, TreeFail fail, gpointer data, GCancellable *cancel);

/* ---- jobs (job.c) ------------------------------------------------------------ */
typedef struct Job Job;
Job *job_run(Win *w, gboolean move, GList *sources, GFile *dest);
Job *job_extract(Win *w, GList *archives, GFile *to);   /* to NULL: next to each */
/* password: NULL = none (zip only; the job keeps its own copy and wipes it) */
Job *job_compress(Win *w, GList *sources, GFile *out, int format, int level, const char *password, int enc);
/* the permissions of everything inside folder: files to file_mode, folders to dir_mode (-1: left
 * as they are); count: how many items, for the bar */
Job *job_chmod(Win *w, GFile *folder, int file_mode, int dir_mode, guint64 count);
void job_cancel(Job *j);

/* archive.c: packing and unpacking with libarchive (worker thread) */
typedef struct { const char *name, *ext; } ArcFormat;
extern const ArcFormat ARC_FORMATS[];
extern const int ARC_N_FORMATS;
#define ARC_ZIP 0                /* indexes into ARC_FORMATS */
#define ARC_7Z 4
/* how hard to pack; NONE (stored) only for zip and 7z; NORMAL = each format's own default */
typedef enum { ARC_LEVEL_NONE, ARC_LEVEL_FAST, ARC_LEVEL_NORMAL, ARC_LEVEL_BEST } ArcLevel;
typedef enum { ARC_ENC_AES256, ARC_ENC_ZIPCRYPTO } ArcEnc;
#define ARC_MIN_PASSWORD 12      /* characters, below it Compress stays off */
typedef void (*ArcProgress)(gpointer data, const char *name, double frac);
/* asked when an entry needs a password; again: the last one was wrong. NULL = give up */
typedef const char *(*ArcPassword)(gpointer data, gboolean again);
char *arc_stem(const char *name);
gboolean arc_can_encrypt(void);  /* libarchive built with crypto */
gboolean arc_extract(const char *archive, const char *dir, GCancellable *cancel, ArcProgress cb,
                     ArcPassword ask, gpointer data, GError **err);
gboolean arc_create(const char *out, int format, int level, const char *password, int enc, char **paths,
                    const char *base, GCancellable *cancel, ArcProgress cb, gpointer data, GError **err);

/* ---- places (places.c) -------------------------------------------------------- */
void places_fill_bookmarks(Win *w);
gboolean path_on_network(const char *path);
/* the Computer column (places.c); its rows' kind is in C_MTIME */
enum { K_DISK, K_MOUNT, K_VOLUME, K_CONNECT, K_UD_MOUNTED, K_UD_UNMOUNTED, K_UD_LOCKED, K_NET };
void computer_refresh_all(void);                /* every window's Computer column */
gboolean computer_select_path(Win *w, const char *path);   /* select the row of that mount; FALSE if none */
void net_leave_everywhere(const char *mount_dir);          /* every window steps out of it */

/* ---- network places (net.c: connections, millerx-mount; netstore.c: passwords; netset.c: Settings) ---- */
typedef struct {
    char *id;                  /* "c-…" in ~/.config/millerx/servers; NULL/"" for a new one */
    char *name, *type;         /* type: sftp, smb, rsh */
    char *host, *user, *folder, *share, *domain, *keyfile;
    int port;                  /* 0: the protocol's own */
    gboolean use_key;          /* sftp: log in with an ssh key (keyfile, or ssh's own) */
    gboolean remember;         /* its password (or key passphrase) is kept in servers.pw */
} NetConn;
typedef void (*NetDone)(Win *w, const char *folder, gpointer data);
typedef void (*NetRowFn)(Column *c, const char *name, const char *mount, GObject *obj, const char *info);
GPtrArray *net_conns(void);
NetConn *net_conn_find(GPtrArray *a, const char *id);
NetConn *net_conn_copy(const NetConn *c);
void net_conn_free(NetConn *c);
gboolean net_conn_save(NetConn *c, GError **err);
gboolean net_conn_delete(const char *id, GError **err);
char *net_conn_url(const NetConn *c);
char *net_conn_mount(const NetConn *c);
gboolean net_is_url(const char *s);
char *net_dir(void);
gboolean net_mounted(const char *dir);
gboolean net_is_ours(const char *mount_dir);
char *net_mount_root(const char *path);
char *net_address(const char *path);
char *net_title(const char *path);
char *net_shown_path(GFile *f);                 /* sftp://biz/var on a server, else the path */
GPtrArray *net_ssh_hosts(void);                 /* name, where, name, where … */
gboolean net_host_hidden(const char *name, const char *where);
void net_host_set_hidden(const char *name, gboolean hide);
void net_connect(Win *w, const NetConn *c, NetDone done, gpointer data);
void net_open_url(Win *w, const char *url, NetDone done, gpointer data);
void net_show(Win *w, const char *folder);
void net_disconnect(Win *w, const char *mount_dir);
void net_connect_given(Win *w, const NetConn *c, const char *given, NetDone done, gpointer data);
void net_test(Win *w, const NetConn *c, const char *given, GtkWindow *parent);
void places_gvfs_connect(Win *w, const char *addr);   /* ftp://, dav://: GVfs, where installed */
void dialog_settings_at(Win *w, const char *tab);      /* Settings, opened at that tab ("network") */
void net_fill_computer(Column *c, NetRowFn add);
void net_row_activate(Win *w, GObject *o);
GtkWidget *net_secret_entry(void);
char *net_ask_secret(GtkWindow *parent, const char *title, const char *text, const char *why, gboolean *remember,
                     gboolean offer_remember);
int net_askpass_main(int argc, char **argv);    /* millerx --askpass question|secret TITLE TEXT */
void net_connect_window(Win *w);                /* Connect to server…: an address, or a saved one */
GtkWidget *netset_page(Win *w, int max_h);      /* Settings → Network */
gboolean netpw_exists(void);
gboolean netpw_unlocked(void);
gboolean netpw_unlock(GtkWindow *parent);
char *netpw_get(GtkWindow *parent, const char *id);
gboolean netpw_has(const char *id);
gboolean netpw_set(GtkWindow *parent, const char *id, const char *secret);
gboolean netpw_forget(GtkWindow *parent, const char *id);
gboolean netpw_change_master(GtkWindow *parent);
gboolean netpw_forget_all(void);
void netpw_lock(void);
void netpw_wipe(char *s);
gboolean file_is_computer(GFile *f);
void computer_fill(Column *c);
void computer_refresh(Win *w);
void computer_preview(Column *c);
void computer_activate(Column *c);
void computer_menu(Win *w, Column *c, GdkEventButton *ev);
void win_open_computer(Win *w);
void places_bookmark_add(Win *w, GFile *folder);
void places_watch_volumes(Win *w);
void places_devices_changed(void);              /* udisks.c: list the devices again, every window */
void places_device_arrived(GObject *dev);       /* … a stick was plugged in: tell, or mount it */
void places_device_gone(const char *path);      /* … it is gone: its notice too */

/* ---- sticks, disks, discs from udisks2, without GVfs (udisks.c) ------------------------------------ */
enum { UD_SKIP, UD_LOCKED, UD_UNMOUNTED, UD_MOUNTED };
typedef struct {
    GObject *obj;              /* the udisks2 object (a GDBusObject): what the row acts on */
    int state;                 /* UD_LOCKED, UD_UNMOUNTED, UD_MOUNTED */
    gboolean system;           /* the computer's own disk (only listed while not mounted) */
    char *name, *dev, *fs, *mount;
    GIcon *icon;
} UdRow;
/* done: path is the mount point after mounting; err NULL = it worked, "" = cancelled */
typedef void (*UdDone)(Win *w, const char *path, const char *err, gpointer data);
void ud_start(GtkApplication *app);
gboolean ud_ready(void);                        /* udisks2 is there: it lists the devices, not GIO */
GPtrArray *ud_rows(void);                       /* UdRow*, sorted by device */
int ud_state(GObject *dev);
char *ud_name(GObject *dev);
char *ud_describe(GObject *dev);                /* "/dev/sdb1, vfat, 32 GB" */
char *ud_mount_point(GObject *dev);
gboolean ud_auto(GObject *dev);                 /* udisks2 says: mount it by itself if wanted */
gboolean ud_removable(GObject *dev);            /* a stick, card, disc, USB disk or image: "Safe to remove" */
void ud_mount(Win *w, GObject *dev, UdDone done, gpointer data);       /* unlocks first if encrypted */
void ud_unmount(Win *w, GObject *dev, gboolean remove, UdDone done, gpointer data);
GPtrArray *ud_mounts_on_drive(GObject *dev, gboolean remove);          /* what that will unmount */

/* ---- search (search.c) ---------------------------------------------------------------------------- */
void search_build(Win *w, GtkWidget *bar_box, GtkWidget *pane);
void search_open(Win *w);
void search_close(Win *w);
void search_free(Win *w);
/* location.c: what is on disk listed under the location bar as you type, Tab fills in */
void location_suggest(GtkWidget *entry);

/* ---- the trash (trash.c) ------------------------------------------------------------------------ */
gboolean file_in_trash(GFile *f);
gboolean trash_top(GFile *f);
GFile *trash_root_file(void);                 /* trash:///, the trash column's name */
gboolean trash_is_root(GFile *f);
GPtrArray *trash_dirs(void);                  /* your trash folders (home, each disk's): paths */
GPtrArray *trash_local_dirs(void);            /* only this computer's disks' (to watch: a dead server never holds us) */
GPtrArray *trash_items(void);                 /* GFiles right in them (files/NAME) */
guint trash_count(void);
const char *trash_icon(guint n);              /* the trash's icon with n items: the cat or the bin (LOOK) */
void trash_watch(GtkApplication *app);        /* the trash folders watched: every window's trash button follows */
void trash_net_look(void);                    /* the network disks' trash, looked at in a thread of its own */
void win_trash_button_update(Win *w);         /* window.c: shown or not, its icon and tooltip */
gboolean trash_item_info(GFile *f, char **orig, char **when);   /* from its .trashinfo */
GFileInfo *trash_query(GFile *f);             /* ATTRS + the name it had + deletion date */
gboolean trash_delete(GFile *f, GCancellable *cancel, GError **err);
char *trash_shown(GFile *f);                  /* trash:///name/inside, NULL outside the trash */
GPtrArray *trash_chain(GFile *f);             /* names from the trash column down to f */
void trash_menu(Win *w, Column *c, GdkEventButton *ev);
void win_restore(Win *w, GList *files);
void win_empty_trash(Win *w);

/* ---- highlight colour (highlight.c) ------------------------------------------------ */
void highlight_apply(void);
gboolean highlight_system_has(void);
gboolean highlight_system_set(const char *colour, GError **err);    /* NULL removes */

/* ---- thumbnail cache (thumbcache.c) ------------------------------------------------ */
typedef void (*ThumbcacheDone)(guint64 bytes, guint files, guint removed, gpointer data);
void thumbcache_measure(ThumbcacheDone done, gpointer data);
void thumbcache_clean(ThumbcacheDone done, gpointer data);
void thumbcache_clear(ThumbcacheDone done, gpointer data);
void thumbcache_auto_clean(void);

/* ---- dialogs (dialogs.c) ------------------------------------------------------- */
typedef enum { CH_CANCEL, CH_SKIP, CH_BOTH, CH_REPLACE } Choice;
Choice dialog_conflict(Win *w, GFile *src, GFile *dst, gboolean merge, gboolean *for_all);
char *dialog_password(Win *w, const char *archive, gboolean again);   /* NULL = cancelled */
void password_free(char *pw);                                           /* wiped, then freed */
GtkWidget *password_entry_new(void);                                    /* hidden, with an eye to peek */
void dialog_properties(Win *w, GFile *f);
void dialog_properties_multi(Win *w, GList *files);   /* several items: one window for all */
void compare_files(Win *w, GFile *a, GFile *b);        /* the compare program, or diff -u in a window */
void dialog_settings(Win *w);
void dialog_about(Win *w);
void dialog_checksums(Win *w, GFile *f);

#endif
