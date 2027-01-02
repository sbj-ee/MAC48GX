/* update_check.c — Check GitHub for a newer MAC48GX release.
 *
 * Uses the system curl (always present on macOS) via popen, so no new
 * library dependencies. Runs on a detached thread so the UI never blocks.
 */
#ifndef __APPLE__
#define _GNU_SOURCE   /* nftw() on glibc; macOS has it by default */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <pthread.h>
#include <spawn.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include "update_check.h"
#include "update_verify.h"

extern char **environ;

#define RELEASES_API "https://api.github.com/repos/sbj-ee/MAC48GX/releases/latest"

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

static pthread_mutex_t upd_lock = PTHREAD_MUTEX_INITIALIZER;
static int  upd_state  = UPD_IDLE;
static int  upd_silent = 0;
static char upd_tag[64];
static char upd_url[512];
static char *upd_json = NULL;     /* release JSON of the last UPD_NEWER result */
static char  upd_json_tag[64];

static int  inst_state = INST_IDLE;
static char inst_msg[1024];

int version_compare(const char *a, const char *b)
{
    while (*a && !isdigit((unsigned char)*a)) a++;
    while (*b && !isdigit((unsigned char)*b)) b++;
    for (int i = 0; i < 4; i++) {
        long x = strtol(a, (char **)&a, 10);
        long y = strtol(b, (char **)&b, 10);
        if (x != y) return x > y ? 1 : -1;
        if (*a == '.') a++;
        if (*b == '.') b++;
        if (!isdigit((unsigned char)*a) && !isdigit((unsigned char)*b)) break;
    }
    return 0;
}

/* Extract the string value of "key": "..." from a JSON blob (flat search). */
static int json_string(const char *json, const char *key, char *out, int out_len)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return -1;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < out_len - 1) out[n++] = *p++;
    out[n] = 0;
    return n > 0 ? 0 : -1;
}

static void *upd_thread(void *arg)
{
    (void)arg;
    int result = UPD_FAILED;
    char tag[64] = "", url[512] = "";
    FILE *f = popen("curl -fsSL --max-time 10 -H 'Accept: application/vnd.github+json' "
                    "-A MAC48GX/" APP_VERSION " " RELEASES_API " 2>/dev/null", "r");
    if (f) {
        size_t cap = 1 << 16, len = 0, n;
        char *buf = malloc(cap + 1);
        if (buf) {
            while ((n = fread(buf + len, 1, cap - len, f)) > 0) {
                len += n;
                if (len == cap) break;
            }
            buf[len] = 0;
            if (json_string(buf, "tag_name", tag, sizeof(tag)) == 0) {
                if (upd_silent)
                    update_record_check((long)time(NULL));
                if (json_string(buf, "html_url", url, sizeof(url)) != 0)
                    snprintf(url, sizeof(url), "https://github.com/sbj-ee/MAC48GX/releases/latest");
                result = version_compare(tag, APP_VERSION) > 0 ? UPD_NEWER : UPD_CURRENT;
            }
            if (result == UPD_NEWER) {
                pthread_mutex_lock(&upd_lock);
                free(upd_json);
                upd_json = buf;   /* kept for update_install_start() */
                snprintf(upd_json_tag, sizeof(upd_json_tag), "%s", tag);
                pthread_mutex_unlock(&upd_lock);
                buf = NULL;
            }
            free(buf);
        }
        pclose(f);
    }
    int skipped = result == UPD_NEWER && update_is_skipped(tag);
    pthread_mutex_lock(&upd_lock);
    /* Automatic checks stay quiet unless there is something to offer; a
     * skipped version is only offered again by a manual check (Cmd+U). */
    if (upd_silent && (result != UPD_NEWER || skipped)) result = UPD_IDLE;
    snprintf(upd_tag, sizeof(upd_tag), "%s", tag);
    snprintf(upd_url, sizeof(upd_url), "%s", url);
    upd_state = result;
    pthread_mutex_unlock(&upd_lock);
    return NULL;
}

void update_check_start(int silent)
{
    pthread_mutex_lock(&upd_lock);
    if (upd_state == UPD_RUNNING) {
        /* A manual check while a silent one runs should still report. */
        if (!silent) upd_silent = 0;
        pthread_mutex_unlock(&upd_lock);
        return;
    }
    upd_state = UPD_RUNNING;
    upd_silent = silent;
    pthread_mutex_unlock(&upd_lock);

    pthread_t t;
    if (pthread_create(&t, NULL, upd_thread, NULL) == 0) {
        pthread_detach(t);
    } else {
        pthread_mutex_lock(&upd_lock);
        upd_state = silent ? UPD_IDLE : UPD_FAILED;
        pthread_mutex_unlock(&upd_lock);
    }
}

int update_check_poll(char *tag, int tag_len, char *url, int url_len)
{
    int s;
    pthread_mutex_lock(&upd_lock);
    s = upd_state;
    if (s == UPD_NEWER || s == UPD_CURRENT || s == UPD_FAILED) {
        snprintf(tag, tag_len, "%s", upd_tag);
        snprintf(url, url_len, "%s", upd_url);
        upd_state = UPD_IDLE;
    }
    pthread_mutex_unlock(&upd_lock);
    return s;
}

/* ---------------- install ---------------- */

/* Download url to dest with /usr/bin/curl, no shell involved. */
static int curl_fetch(const char *url, const char *dest)
{
    if (!update_url_trusted(url)) return -1;
    char *argv[] = { "/usr/bin/curl", "-fsSL", "--proto", "=https", "--proto-redir", "=https",
                     "--max-redirs", "5", "--max-filesize", "536870912", "--max-time", "600",
                     "-A", "MAC48GX/" APP_VERSION, "-o", (char *)dest, (char *)url, NULL };
    pid_t pid;
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) != 0) return -1;
    int st;
    if (waitpid(pid, &st, 0) < 0) return -1;
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

static char *read_file(const char *path, size_t max, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = malloc(max + 1);
    size_t n = b ? fread(b, 1, max, f) : 0;
    fclose(f);
    if (!b) return NULL;
    b[n] = 0;
    if (len) *len = n;
    return b;
}

int update_tag_valid(const char *tag)
{
    size_t n = strlen(tag);
    if (n < 2 || n > 40 || tag[0] != 'v' || !isdigit((unsigned char)tag[1])) return 0;
    for (const char *p = tag; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') return 0;
    return 1;
}

int update_download_verified(const char *json, const char *tag, const char *asset, const char *dir,
                             const char *pub, update_fetch_fn fetch,
                             char *out_path, int out_len, char *err, int err_len)
{
    char url[512], sums_p[1024], sig_p[1024], pkg_p[1024], want[65], have[65];
    char comment[256], expected[256];
    size_t sums_len = 0;

    if (!update_tag_valid(tag)) {
        snprintf(err, err_len, "The release tag \"%.40s\" isn't a version MAC48GX can install.", tag);
        return -1;
    }
    /* Never install the running version or an older one, even if it is
     * properly signed: an old signed release must not work as a downgrade. */
    if (version_compare(tag, APP_VERSION) <= 0) {
        snprintf(err, err_len, "%s is not newer than this MAC48GX (%s). Nothing was installed.", tag, APP_VERSION);
        return -1;
    }
    if (!asset[0] || strchr(asset, '/') || strstr(asset, "..")) {
        snprintf(err, err_len, "No package to download for this platform.");
        return -1;
    }
    snprintf(sums_p, sizeof(sums_p), "%s/SHA256SUMS", dir);
    snprintf(sig_p, sizeof(sig_p), "%s/SHA256SUMS.minisig", dir);
    snprintf(pkg_p, sizeof(pkg_p), "%s/%s", dir, asset);

    if (release_asset_url(json, "SHA256SUMS", url, sizeof(url)) || fetch(url, sums_p)) {
        snprintf(err, err_len, "This release has no SHA256SUMS (it isn't signed), so it can't be installed from here.");
        return -1;
    }
    if (release_asset_url(json, "SHA256SUMS.minisig", url, sizeof(url)) || fetch(url, sig_p)) {
        snprintf(err, err_len, "This release has no SHA256SUMS.minisig signature, so it can't be installed from here.");
        return -1;
    }
    char *sums = read_file(sums_p, 1 << 20, &sums_len);
    char *sig = read_file(sig_p, 1 << 16, NULL);
    int ok = sums && sig && minisign_verify(pub, (unsigned char *)sums, sums_len, sig) == 0;
    /* The signed comment names the release: a valid signature made for
     * another tag is not accepted for this one. */
    snprintf(expected, sizeof(expected), "MAC48GX %s SHA256SUMS", tag);
    int same_tag = ok && minisign_trusted_comment(sig, comment, sizeof(comment)) == 0 &&
                   strcmp(comment, expected) == 0;
    free(sig);
    if (!ok) {
        free(sums);
        snprintf(err, err_len, "The release's SHA256SUMS signature is not valid. Nothing was installed.");
        return -1;
    }
    if (!same_tag) {
        free(sums);
        snprintf(err, err_len, "The release's SHA256SUMS was signed for a different release than %s. "
                 "Nothing was installed.", tag);
        return -1;
    }
    int listed = checksum_for(sums, asset, want) == 0;
    free(sums);
    if (!listed) {
        snprintf(err, err_len, "%s is not listed in the signed SHA256SUMS.", asset);
        return -1;
    }
    if (release_asset_url(json, asset, url, sizeof(url)) || fetch(url, pkg_p)) {
        unlink(pkg_p);
        snprintf(err, err_len, "Couldn't download %s.", asset);
        return -1;
    }
    if (sha256_file_hex(pkg_p, have) || strcmp(have, want) != 0) {
        unlink(pkg_p);
        snprintf(err, err_len, "%s does not match the signed SHA256SUMS. Nothing was installed.", asset);
        return -1;
    }
    snprintf(out_path, out_len, "%s", pkg_p);
    return 0;
}

/* ---------------- replacing the app bundle ---------------- */

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
    (void)sb; (void)ftw;
    return flag == FTW_DP ? rmdir(path) : unlink(path);
}

static void remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) == 0)
        nftw(path, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
}

/* Run argv[0] with argv, output discarded; 0 if it exited with status 0. */
static int run_quiet(char *const argv[])
{
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int st = 0, ok;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    ok = posix_spawn(&pid, argv[0], &fa, NULL, argv, environ) == 0 && waitpid(pid, &st, 0) > 0 &&
         WIFEXITED(st) && WEXITSTATUS(st) == 0;
    posix_spawn_file_actions_destroy(&fa);
    return ok ? 0 : -1;
}

#ifdef __APPLE__
/* ditto keeps the bundle's symlinks, permissions and code signature. */
static int ditto_copy(const char *src, const char *dst)
{
    char *argv[] = { "/usr/bin/ditto", (char *)src, (char *)dst, NULL };
    return run_quiet(argv);
}

#endif

int update_running_bundle(char *out, size_t out_len)
{
#ifdef __APPLE__
    char exe[PATH_MAX], real[PATH_MAX];
    uint32_t n = sizeof(exe);
    if (_NSGetExecutablePath(exe, &n) != 0 || !realpath(exe, real)) return -1;
    /* .../MAC48GX.app/Contents/MacOS/MAC48GX */
    for (int i = 0; i < 3; i++) {
        char *slash = strrchr(real, '/');
        if (!slash) return -1;
        *slash = 0;
    }
    size_t l = strlen(real);
    if (l < 5 || strcmp(real + l - 4, ".app") != 0 || l >= out_len) return -1;
    memcpy(out, real, l + 1);
    return 0;
#else
    (void)out; (void)out_len;
    return -1;
#endif
}

int update_swap_bundle(const char *src_app, const char *bundle, update_copy_fn copy,
                       char *err, int err_len)
{
    char staged[PATH_MAX], old[PATH_MAX], exe[PATH_MAX];
    snprintf(staged, sizeof(staged), "%s.new", bundle);
    snprintf(old, sizeof(old), "%s.old", bundle);
    snprintf(exe, sizeof(exe), "%s/Contents/MacOS/MAC48GX", staged);
    remove_tree(staged);
    remove_tree(old);

    if (copy(src_app, staged) != 0) {
        remove_tree(staged);
        snprintf(err, err_len, "Couldn't copy the new MAC48GX.app next to %s.", bundle);
        return -1;
    }
    if (access(exe, X_OK) != 0) {
        remove_tree(staged);
        snprintf(err, err_len, "The new MAC48GX.app is incomplete (no Contents/MacOS/MAC48GX).");
        return -1;
    }
    if (rename(bundle, old) != 0) {
        remove_tree(staged);
        snprintf(err, err_len, "Couldn't move the old %s aside (no permission?).", bundle);
        return -1;
    }
    if (rename(staged, bundle) != 0) {
        rename(old, bundle);   /* put the old one back */
        remove_tree(staged);
        snprintf(err, err_len, "Couldn't put the new MAC48GX.app in place of %s.", bundle);
        return -1;
    }
    remove_tree(old);
    return 0;
}

#ifdef __APPLE__
/* Mount the verified .dmg read-only and swap its MAC48GX.app in for bundle. */
static int install_from_dmg(const char *dmg, const char *bundle, const char *workdir,
                            char *err, int err_len)
{
    char mnt[PATH_MAX], src[PATH_MAX];
    struct stat st;
    snprintf(mnt, sizeof(mnt), "%s/mnt", workdir);
    snprintf(src, sizeof(src), "%s/MAC48GX.app", mnt);
    if (mkdir(mnt, 0700) != 0) {
        snprintf(err, err_len, "Couldn't create a folder to open the disk image in.");
        return -1;
    }
    char *attach[] = { "/usr/bin/hdiutil", "attach", "-nobrowse", "-readonly", "-noautoopen",
                       "-mountpoint", mnt, (char *)dmg, NULL };
    if (run_quiet(attach) != 0) {
        snprintf(err, err_len, "Couldn't open the disk image.");
        return -1;
    }
    int rc;
    if (stat(src, &st) != 0 || !S_ISDIR(st.st_mode)) {
        snprintf(err, err_len, "The disk image has no MAC48GX.app.");
        rc = -1;
    } else {
        rc = update_swap_bundle(src, bundle, ditto_copy, err, err_len);
    }
    char *detach[] = { "/usr/bin/hdiutil", "detach", mnt, "-quiet", NULL };
    if (run_quiet(detach) != 0) {
        char *force[] = { "/usr/bin/hdiutil", "detach", mnt, "-force", "-quiet", NULL };
        run_quiet(force);
    }
    return rc;
}

#endif

/* ---------------- Linux: install the verified .deb in place ---------------- */

#define LINUX_PKEXEC   "/usr/bin/pkexec"
#define LINUX_APT_GET  "/usr/bin/apt-get"
#define LINUX_DEB_EXE  "/usr/lib/mac48gx/MAC48GX"   /* the binary the .deb installs */
#define LINUX_LAUNCHER "/usr/bin/mac48gx"           /* the launcher the .deb installs */

/* 1 when path is absolute, has no "." or ".." component, no empty component
 * and no control characters. */
static int clean_absolute_path(const char *path)
{
    if (!path || path[0] != '/') return 0;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return 0;
    const char *c = path + 1;
    while (*c) {
        const char *e = strchr(c, '/');
        size_t n = e ? (size_t)(e - c) : strlen(c);
        if (n == 0 && e) return 0;                          /* "//" */
        if ((n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) return 0;
        if (!e) break;
        c = e + 1;
    }
    return 1;
}

int update_linux_install_argv(const char *deb_path, int verified, char **argv, int argv_len)
{
    if (!argv || argv_len < 6) return -1;
    argv[0] = NULL;
    if (!verified || !clean_absolute_path(deb_path)) return -1;
    size_t n = strlen(deb_path);
    if (n < 5 || strcmp(deb_path + n - 4, ".deb") != 0) return -1;
    argv[0] = LINUX_PKEXEC;
    argv[1] = LINUX_APT_GET;
    argv[2] = "install";
    argv[3] = "-y";
    argv[4] = (char *)deb_path;
    argv[5] = NULL;
    return 0;
}

/* 1 when the file's folder is owned by this user with mode 0700 and the
 * file is a regular file (not a symlink) owned by this user that nobody
 * else can write. */
static int in_private_dir(const char *path)
{
    char dir[PATH_MAX];
    struct stat st;
    if (strlen(path) >= sizeof(dir)) return 0;
    strcpy(dir, path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return 0;
    *slash = 0;
    if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 0777) != 0700)
        return 0;
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 0022))
        return 0;
    return 1;
}

/* Check the downloaded package again, from the signature up, right before
 * it is handed to pkexec: the signature on SHA256SUMS, the trusted comment
 * naming this release, and the .deb's SHA-256. */
static int reverify_package(const char *dir, const char *asset, const char *tag, const char *pub)
{
    char p[PATH_MAX], want[65], have[65], comment[256], expected[256];
    size_t sums_len = 0;
    snprintf(p, sizeof(p), "%s/SHA256SUMS", dir);
    char *sums = read_file(p, 1 << 20, &sums_len);
    snprintf(p, sizeof(p), "%s/SHA256SUMS.minisig", dir);
    char *sig = read_file(p, 1 << 16, NULL);
    int ok = sums && sig && minisign_verify(pub, (unsigned char *)sums, sums_len, sig) == 0;
    snprintf(expected, sizeof(expected), "MAC48GX %s SHA256SUMS", tag);
    ok = ok && minisign_trusted_comment(sig, comment, sizeof(comment)) == 0 &&
         strcmp(comment, expected) == 0;
    ok = ok && checksum_for(sums, asset, want) == 0;
    free(sums);
    free(sig);
    if (!ok) return -1;
    snprintf(p, sizeof(p), "%s/%s", dir, asset);
    if (sha256_file_hex(p, have) != 0 || strcmp(have, want) != 0) return -1;
    return 0;
}

/* Like run_quiet(), but returns the exit status (128 + signal when killed),
 * or -1 if the program couldn't be started. pkexec uses 126 and 127. */
static int linux_run_real(char *const argv[], void *ctx)
{
    (void)ctx;
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int st = 0;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    int rc = posix_spawn(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return -1;
}

static int is_executable(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

static void manual_message(char *msg, int msg_len, const char *why, const char *tag, const char *path)
{
    snprintf(msg, msg_len,
             "%s%sMAC48GX %s was downloaded and its signature and SHA-256 were verified:\n\n%s\n\n"
             "Install it from a terminal, then restart MAC48GX:\n\n  sudo apt install %s",
             why, why[0] ? "\n\n" : "", tag, path, path);
}

int update_linux_install_deb(const char *dir, const char *deb_path, const char *tag, const char *asset,
                             const char *pubkey_b64, const char *running_exe,
                             const char *pkexec, const char *apt_get, update_run_fn run, void *ctx,
                             char *msg, int msg_len)
{
    char why[300] = "";
    char *argv[6];

    if (!run) run = linux_run_real;
    if (!is_executable(pkexec) || !is_executable(apt_get)) {
        manual_message(msg, msg_len, "pkexec or apt-get isn't available, so MAC48GX can't install the update itself.",
                       tag, deb_path);
        return INST_DONE;
    }
    if (!running_exe || strcmp(running_exe, LINUX_DEB_EXE) != 0) {
        snprintf(why, sizeof(why), "This MAC48GX (%.120s) wasn't installed from the .deb, so the package "
                 "wasn't installed in its place automatically.", running_exe ? running_exe : "unknown");
        manual_message(msg, msg_len, why, tag, deb_path);
        return INST_DONE;
    }
    if (update_linux_install_argv(deb_path, 1, argv, 6) != 0 || !in_private_dir(deb_path)) {
        snprintf(msg, msg_len, "The verified package isn't in a private folder, so it wasn't installed. "
                 "Nothing was installed.");
        return INST_FAILED;
    }
    /* Last check before root sees the file. */
    if (reverify_package(dir, asset, tag, pubkey_b64) != 0) {
        snprintf(msg, msg_len, "The downloaded package changed after it was verified. Nothing was installed.");
        return INST_FAILED;
    }
    int code = run(argv, ctx);
    if (code == 0) {
        snprintf(msg, msg_len, "MAC48GX %s is installed.\nRestart MAC48GX to start using it.", tag);
        return INST_INSTALLED;
    }
    if (code == 126)
        snprintf(why, sizeof(why), "The password prompt was canceled, so the update wasn't installed.");
    else if (code == 127)
        snprintf(why, sizeof(why), "Authorization wasn't granted, so the update wasn't installed.");
    else if (code < 0)
        snprintf(why, sizeof(why), "The installer couldn't be started, so the update wasn't installed.");
    else
        snprintf(why, sizeof(why), "apt-get couldn't install the update (exit %d).", code);
    manual_message(msg, msg_len, why, tag, deb_path);
    return INST_DONE;
}

/* ---------------- install thread ---------------- */

static char inst_bundle[PATH_MAX];   /* the bundle that was replaced (for relaunch) */
static int  inst_linux = 0;          /* Linux: the .deb was installed in place (for relaunch) */

static void *inst_thread(void *arg)
{
    (void)arg;
    char *json, tag[64], dir[512], path[1024], err[512], bundle[PATH_MAX], pkg[128];
    pthread_mutex_lock(&upd_lock);
    json = upd_json ? strdup(upd_json) : NULL;
    snprintf(tag, sizeof(tag), "%s", upd_json_tag);
    pthread_mutex_unlock(&upd_lock);
    release_package_name(tag, pkg, sizeof(pkg));

    int state = INST_FAILED;
    char msg[1024] = "No release to install. Check for updates first.";
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof(dir), "%s/MAC48GX-update-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (json && mkdtemp(dir)) {
        if (update_download_verified(json, tag, pkg, dir, UPDATE_SIGNING_PUBLIC_KEY, curl_fetch,
                                     path, sizeof(path), err, sizeof(err)) != 0) {
            snprintf(msg, sizeof(msg), "%s", err);
            remove_tree(dir);
        }
#ifdef __APPLE__
        else if (update_running_bundle(bundle, sizeof(bundle)) == 0 &&
                 install_from_dmg(path, bundle, dir, err, sizeof(err)) == 0) {
            state = INST_INSTALLED;
            snprintf(msg, sizeof(msg), "MAC48GX %s is installed.\nRestart MAC48GX to start using it.", tag);
            pthread_mutex_lock(&upd_lock);
            snprintf(inst_bundle, sizeof(inst_bundle), "%s", bundle);
            pthread_mutex_unlock(&upd_lock);
            remove_tree(dir);
        } else {
            /* Not running from an app bundle, or the swap failed: fall back
             * to the verified disk image for a drag-to-Applications install. */
            char why[600] = "";
            if (update_running_bundle(bundle, sizeof(bundle)) == 0)
                snprintf(why, sizeof(why), "%s\n\n", err);
            char *argv[] = { "/usr/bin/open", path, NULL };
            if (run_quiet(argv) == 0) {
                state = INST_DONE;
                snprintf(msg, sizeof(msg),
                         "%sMAC48GX %s was downloaded and verified, and the disk image is open.\n"
                         "Drag MAC48GX.app to Applications, then quit and reopen MAC48GX.", why, tag);
            } else {
                snprintf(msg, sizeof(msg), "%sThe verified disk image is at\n%s\nOpen it from Finder.", why, path);
            }
        }
#else
        else {
            /* Linux: install the verified .deb with pkexec apt-get, then
             * offer a restart. If pkexec is missing, canceled or fails, keep
             * the verified package and show the sudo apt install command. */
            (void)bundle;
            chmod(dir, 0700);
            chmod(path, 0600);
            char exe[PATH_MAX] = "";
            ssize_t en = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
            if (en > 0) exe[en] = 0; else exe[0] = 0;
            state = update_linux_install_deb(dir, path, tag, pkg, UPDATE_SIGNING_PUBLIC_KEY, exe,
                                             LINUX_PKEXEC, LINUX_APT_GET, NULL, NULL, msg, sizeof(msg));
            if (state == INST_INSTALLED) {
                pthread_mutex_lock(&upd_lock);
                inst_linux = 1;
                pthread_mutex_unlock(&upd_lock);
                remove_tree(dir);
            } else if (state == INST_FAILED) {
                remove_tree(dir);
            }
        }
#endif
    }
    free(json);
    pthread_mutex_lock(&upd_lock);
    inst_state = state;
    snprintf(inst_msg, sizeof(inst_msg), "%s", msg);
    pthread_mutex_unlock(&upd_lock);
    return NULL;
}

void update_relaunch(void)
{
    char bundle[PATH_MAX];
    pthread_mutex_lock(&upd_lock);
    snprintf(bundle, sizeof(bundle), "%s", inst_bundle);
    pthread_mutex_unlock(&upd_lock);
#ifndef __APPLE__
    int linux_installed;
    pthread_mutex_lock(&upd_lock);
    linux_installed = inst_linux;
    pthread_mutex_unlock(&upd_lock);
    if (linux_installed) {
        /* Start the new version through the launcher the .deb installs, by
         * full path, so it finds its ROM, RAM and fonts. Don't wait for it. */
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
        pid_t pid;
        char *launch[] = { LINUX_LAUNCHER, NULL };
        if (posix_spawn(&pid, launch[0], NULL, &attr, launch, environ) != 0) {
            char *direct[] = { LINUX_DEB_EXE, NULL };
            posix_spawn(&pid, direct[0], NULL, &attr, direct, environ);
        }
        posix_spawnattr_destroy(&attr);
        return;
    }
#endif
    if (!bundle[0]) return;
    char *argv[] = { "/usr/bin/open", "-n", bundle, NULL };
    run_quiet(argv);
}

void update_install_start(void)
{
    pthread_mutex_lock(&upd_lock);
    if (inst_state == INST_RUNNING) { pthread_mutex_unlock(&upd_lock); return; }
    inst_state = INST_RUNNING;
    pthread_mutex_unlock(&upd_lock);
    pthread_t t;
    if (pthread_create(&t, NULL, inst_thread, NULL) == 0) {
        pthread_detach(t);
    } else {
        pthread_mutex_lock(&upd_lock);
        inst_state = INST_FAILED;
        snprintf(inst_msg, sizeof(inst_msg), "Couldn't start the download.");
        pthread_mutex_unlock(&upd_lock);
    }
}

int update_install_poll(char *message, int message_len)
{
    pthread_mutex_lock(&upd_lock);
    int s = inst_state;
    if (s == INST_DONE || s == INST_INSTALLED || s == INST_FAILED) {
        snprintf(message, message_len, "%s", inst_msg);
        inst_state = INST_IDLE;
    }
    pthread_mutex_unlock(&upd_lock);
    return s;
}

/* ---------------- check-at-startup preference ---------------- */

static void pref_path(char *out, size_t len)
{
    const char *home = getenv("HOME");
    snprintf(out, len, "%s/.droid48/check-updates-at-startup", home ? home : ".");
}

int update_check_at_startup_enabled(void)
{
    char p[1024];
    pref_path(p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) return 1;
    int c = fgetc(f);
    fclose(f);
    return c != '0';
}

void update_set_check_at_startup(int on)
{
    char p[1024];
    pref_path(p, sizeof(p));
    FILE *f = fopen(p, "w");
    if (!f) return;
    fputs(on ? "1\n" : "0\n", f);
    fclose(f);
}

/* ---------------- skipped version and once-a-day checks ---------------- */

static void state_path(const char *name, char *out, size_t len)
{
    const char *home = getenv("HOME");
    snprintf(out, len, "%s/.droid48/%s", home ? home : ".", name);
}

static void read_line(const char *name, char *out, size_t len)
{
    char p[1024];
    state_path(name, p, sizeof(p));
    out[0] = 0;
    FILE *f = fopen(p, "r");
    if (!f) return;
    if (fgets(out, (int)len, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

static void write_line(const char *name, const char *value)
{
    char p[1024];
    state_path(name, p, sizeof(p));
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "%s\n", value);
    fclose(f);
}

void update_skip_version(const char *tag)
{
    write_line("update-skipped-version", tag);
}

int update_is_skipped(const char *tag)
{
    char skipped[64];
    read_line("update-skipped-version", skipped, sizeof(skipped));
    return skipped[0] && strcmp(skipped, tag) == 0;
}

void update_record_check(long now)
{
    char v[32];
    snprintf(v, sizeof(v), "%ld", now);
    write_line("update-last-check", v);
}

int update_startup_check_due(long now)
{
    char v[32];
    if (!update_check_at_startup_enabled()) return 0;
    read_line("update-last-check", v, sizeof(v));
    if (!v[0]) return 1;
    long last = strtol(v, NULL, 10);
    /* A clock that went backwards (last check "in the future") checks again. */
    return now - last >= UPDATE_CHECK_INTERVAL || now < last;
}

/* ---------------- release notes ---------------- */

/* Append the UTF-8 encoding of code point c (BMP only) to out. */
static size_t put_utf8(char *out, size_t n, size_t cap, unsigned c)
{
    if (c < 0x80) { if (n + 1 < cap) out[n++] = (char)c; }
    else if (c < 0x800) {
        if (n + 2 < cap) { out[n++] = (char)(0xC0 | c >> 6); out[n++] = (char)(0x80 | (c & 0x3F)); }
    } else if (n + 3 < cap) {
        out[n++] = (char)(0xE0 | c >> 12);
        out[n++] = (char)(0x80 | (c >> 6 & 0x3F));
        out[n++] = (char)(0x80 | (c & 0x3F));
    }
    return n;
}

int update_notes_from_json(const char *json, char *out, int out_len)
{
    const char *p = strstr(json, "\"body\"");
    size_t n = 0, cap = (size_t)out_len;
    int line_start = 1;
    out[0] = 0;
    if (!p || out_len < 8) return -1;
    p += 6;
    while (*p == ' ' || *p == ':' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return -1;   /* "body": null */
    p++;
    while (*p && *p != '"' && n + 4 < cap) {
        unsigned c = (unsigned char)*p++;
        if (c == '\\') {
            char e = *p ? *p++ : 0;
            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = ' '; break;
            case 'r': continue;
            case 'u': {
                char hex[5] = {0};
                for (int i = 0; i < 4 && isxdigit((unsigned char)*p); i++) hex[i] = *p++;
                c = (unsigned)strtoul(hex, NULL, 16);
                if (c >= 0xD800 && c <= 0xDFFF) c = '?';   /* no astral planes */
                break;
            }
            default: c = (unsigned char)e; break;   /* \" \\ \/ */
            }
        }
        /* Plain text for a message box: drop Markdown heading marks and bold. */
        if (line_start && c == '#') {
            while (*p == '#') p++;
            if (*p == ' ') p++;
            continue;
        }
        if (c == '*' && *p == '*') { p++; continue; }
        if (c == 0) break;
        n = put_utf8(out, n, cap, c);
        line_start = c == '\n';
    }
    out[n] = 0;
    if (*p && *p != '"') {
        /* Out of room: end at the last whole line and say there is more. */
        char *nl = strrchr(out, '\n');
        if (nl && nl > out) n = (size_t)(nl - out);
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == ' ')) n--;
        if (n + 6 < cap) { memcpy(out + n, "\n\xe2\x80\xa6", 5); n += 4; }
        out[n] = 0;
        return 0;
    }
    /* trim trailing blank lines */
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == ' ')) out[--n] = 0;
    return n > 0 ? 0 : -1;
}

int update_release_notes(char *out, int out_len)
{
    int rc = -1;
    pthread_mutex_lock(&upd_lock);
    if (upd_json) rc = update_notes_from_json(upd_json, out, out_len);
    pthread_mutex_unlock(&upd_lock);
    return rc;
}
