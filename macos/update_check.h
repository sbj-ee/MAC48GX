/* update_check.h — Check GitHub for a newer MAC48GX release. */
#ifndef UPDATE_CHECK_H
#define UPDATE_CHECK_H

#include <stddef.h>

enum {
    UPD_IDLE = 0,     /* nothing in flight / result consumed */
    UPD_RUNNING,      /* background fetch in progress */
    UPD_NEWER,        /* newer release available */
    UPD_CURRENT,      /* already on latest */
    UPD_FAILED        /* network / parse error */
};

/* Start a background check. silent=1 means only report if newer. */
void update_check_start(int silent);

/* Poll from the UI thread; returns UPD_* and fills tag/url when done.
 * Returns UPD_IDLE for silent checks that found nothing to report. */
int update_check_poll(char *tag, int tag_len, char *url, int url_len);

/* ---- Install (same flow as ztodo/zterminal): download SHA256SUMS +
 * SHA256SUMS.minisig, verify the minisign signature with the embedded key
 * and that its trusted comment names this release, download the .dmg and
 * check its SHA-256. Then mount the .dmg and replace the running
 * MAC48GX.app with its copy (INST_INSTALLED: offer a restart). When the app
 * isn't running from a bundle, or the swap fails, the verified .dmg is
 * opened for a drag-to-Applications install instead (INST_DONE).
 * Call after update_check_poll() returned UPD_NEWER. */
enum {
    INST_IDLE = 0,
    INST_RUNNING,
    INST_DONE,        /* verified and opened for a manual install; message says so */
    INST_INSTALLED,   /* verified and installed over the running app: offer a restart */
    INST_FAILED       /* message says why; nothing was opened */
};
void update_install_start(void);
int update_install_poll(char *message, int message_len);

/* Relaunch the bundle that INST_INSTALLED replaced (open -n). Call after
 * the calculator state has been saved, just before exiting. */
void update_relaunch(void);

/* Release notes of the last UPD_NEWER result as plain text (Markdown
 * heading and bold marks removed, cut at a line when too long); 0 if any. */
int update_release_notes(char *out, int out_len);
int update_notes_from_json(const char *json, char *out, int out_len);

/* "Skip This Version": automatic checks stay quiet about this tag (a newer
 * one is offered again); Cmd+U still offers it. ~/.droid48/update-skipped-version */
void update_skip_version(const char *tag);
int update_is_skipped(const char *tag);

/* Automatic checks run at most once a day: due when the startup check is
 * enabled and the last one (~/.droid48/update-last-check) is a day old. */
#define UPDATE_CHECK_INTERVAL (24L * 60 * 60)
int update_startup_check_due(long now);
void update_record_check(long now);

/* Release tags MAC48GX installs: v<digit>[A-Za-z0-9.-]*, at most 40 chars. */
int update_tag_valid(const char *tag);

/* The .app this process runs from (macOS), or -1 when not in a bundle. */
int update_running_bundle(char *out, size_t out_len);

/* Put a copy of src_app in place of bundle: copy to <bundle>.new, check it
 * has Contents/MacOS/MAC48GX, move bundle to <bundle>.old, rename the new
 * one in, delete the old one. On any failure the original bundle is left
 * (or put back) in place. copy(src, dst) returns 0 on success. */
typedef int (*update_copy_fn)(const char *src, const char *dst);
int update_swap_bundle(const char *src_app, const char *bundle, update_copy_fn copy,
                       char *err, int err_len);

/* Linux: build the argv that installs a verified .deb:
 *   /usr/bin/pkexec /usr/bin/apt-get install -y <deb_path>
 * argv gets 6 entries (the last NULL). Returns -1, with argv[0] NULL, when
 * the package isn't verified, the path isn't absolute and clean (no "." or
 * ".." components), or it isn't a .deb. No shell is involved. */
int update_linux_install_argv(const char *deb_path, int verified, char **argv, int argv_len);

/* Run an installer argv (no shell); returns its exit status, or -1 if it
 * couldn't be started. */
typedef int (*update_run_fn)(char *const argv[], void *ctx);

/* Linux: install the verified .deb at deb_path (asset, in dir) in place.
 * Checks pkexec and apt-get exist, that this process runs the binary the
 * .deb installs (running_exe == /usr/lib/mac48gx/MAC48GX), that the file is
 * in a private 0700 folder owned by this user, and verifies the package
 * again (signature, trusted comment for tag, SHA-256). Then runs
 * update_linux_install_argv() through run (NULL: posix_spawn, no shell).
 * Returns INST_INSTALLED (offer a restart), INST_DONE (not installed; msg
 * says why and gives the sudo apt install command; keep the package), or
 * INST_FAILED (msg says why; delete the download). */
int update_linux_install_deb(const char *dir, const char *deb_path, const char *tag, const char *asset,
                             const char *pubkey_b64, const char *running_exe,
                             const char *pkexec, const char *apt_get, update_run_fn run, void *ctx,
                             char *msg, int msg_len);

/* asset is the package file to fetch: release_package_name() (the .dmg on
 * macOS, the .deb on Linux). On Linux the verified .deb is kept and the
 * dialog installs it in place with pkexec apt-get and offers a restart
 * (INST_INSTALLED), or, when that isn't possible, gives the
 * `sudo apt install` command (INST_DONE).
 * Run the verified download in the calling thread (the tests use this with
 * a fake fetcher). fetch(url, dest_path) returns 0 on success. dir must
 * exist. On success *out_path is the verified .dmg. */
typedef int (*update_fetch_fn)(const char *url, const char *dest_path);
int update_download_verified(const char *release_json, const char *tag, const char *asset, const char *dir,
                             const char *pubkey_b64, update_fetch_fn fetch,
                             char *out_path, int out_len, char *err, int err_len);

/* Check-at-startup preference: ~/.droid48/check-updates-at-startup ("0" off).
 * Default on. Toggled with Cmd+Shift+U. */
int update_check_at_startup_enabled(void);
void update_set_check_at_startup(int on);

/* Compare two versions like "v1.2.3" / "1.2". Returns >0 if a newer than b. */
int version_compare(const char *a, const char *b);

#endif
