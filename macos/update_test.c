/* update_test.c — headless tests for the signed updater (no SDL, no network).
 * Run from macos/: make test-update */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "update_check.h"
#include "update_verify.h"
#include "third_party/monocypher/monocypher.h"
#include "third_party/monocypher/monocypher-ed25519.h"

static int fails = 0, passes = 0;
#define CHECK(c) do { if (c) passes++; else { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const char *TEST_PUB = "RWSLgkbIFSEuRS5xAEv9bP6Ma6NWSf7wuuDwLKeT++2GUiloG7OAZjVS";

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("missing fixture %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) exit(2);
    b[n] = 0;
    fclose(f);
    if (len) *len = (size_t)n;
    return b;
}

static void b64(const unsigned char *in, int n, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int o = 0;
    for (int i = 0; i < n; i += 3) {
        int v = in[i] << 16 | (i + 1 < n ? in[i+1] << 8 : 0) | (i + 2 < n ? in[i+2] : 0);
        out[o++] = t[v >> 18 & 63]; out[o++] = t[v >> 12 & 63];
        out[o++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = 0;
}

/* ---- a throwaway key and a mock "GitHub" made of local files ---- */
static unsigned char sk[64], pk[32];
static const unsigned char keyid[8] = {1,2,3,4,5,6,7,8};
static char pub_b64[64];
static char srcdir[256];

static void make_minisig(const unsigned char *msg, size_t len, const char *trusted, char *out, size_t cap)
{
    unsigned char h[64], sig[74], s2[64], buf[64 + 256];
    char a[128], b[128];
    crypto_blake2b(h, 64, msg, len);
    memcpy(sig, "ED", 2); memcpy(sig + 2, keyid, 8);
    crypto_ed25519_sign(sig + 10, sk, h, 64);
    memcpy(buf, sig + 10, 64); memcpy(buf + 64, trusted, strlen(trusted));
    crypto_ed25519_sign(s2, sk, buf, 64 + strlen(trusted));
    b64(sig, 74, a); b64(s2, 64, b);
    snprintf(out, cap, "untrusted comment: test\n%s\ntrusted comment: %s\n%s\n", a, trusted, b);
}

/* fetch() for tests: URL https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/<name>
 * copies srcdir/<name>. */
static int fake_fetch(const char *url, const char *dest)
{
    if (!update_url_trusted(url)) return -1;
    const char *name = strrchr(url, '/') + 1;
    char src[512];
    snprintf(src, sizeof(src), "%s/%s", srcdir, name);
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dest, "wb");
    char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
    fclose(in); fclose(out);
    return 0;
}

static void write_file(const char *dir, const char *name, const void *data, size_t len)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", dir, name);
    FILE *f = fopen(p, "wb"); fwrite(data, 1, len, f); fclose(f);
}

static const char *JSON =
    "{\"tag_name\":\"v9.0.0\",\"html_url\":\"https://github.com/sbj-ee/MAC48GX/releases/tag/v9.0.0\",\"assets\":["
    "{\"name\":\"MAC48GX-v9.0.0.dmg\",\"browser_download_url\":\"https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/MAC48GX-v9.0.0.dmg\"},"
    "{\"name\":\"SHA256SUMS\",\"browser_download_url\":\"https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/SHA256SUMS\"},"
    "{\"name\":\"SHA256SUMS.minisig\",\"browser_download_url\":\"https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/SHA256SUMS.minisig\"}]}";

static const char *sign_comment = "MAC48GX v9.0.0 SHA256SUMS";

static void setup_release(const char *dmg_body, const char *listed_body, int sign_ok)
{
    char h[65], sums[256], sig[1024];
    sha256_hex((const unsigned char *)listed_body, strlen(listed_body), h);
    snprintf(sums, sizeof(sums), "%s  MAC48GX-v9.0.0.dmg\n", h);
    write_file(srcdir, "MAC48GX-v9.0.0.dmg", dmg_body, strlen(dmg_body));
    write_file(srcdir, "SHA256SUMS", sums, strlen(sums));
    make_minisig((const unsigned char *)sums, strlen(sums), sign_comment, sig, sizeof(sig));
    if (!sign_ok) sig[30] = sig[30] == 'A' ? 'B' : 'A';
    write_file(srcdir, "SHA256SUMS.minisig", sig, strlen(sig));
}

#ifndef __APPLE__
/* ---- Linux: install the verified .deb in place with pkexec apt-get ---- */
static int fake_code, fake_calls;
static char fake_argv[6][512];
static int fake_argc;

static int fake_run(char *const argv[], void *ctx)
{
    (void)ctx;
    fake_calls++;
    fake_argc = 0;
    for (int i = 0; argv[i] && i < 6; i++) {
        snprintf(fake_argv[i], sizeof(fake_argv[i]), "%s", argv[i]);
        fake_argc++;
    }
    return fake_code;
}

static void linux_install_tests(void)
{
    char *argv[6];
    const char *good = "/tmp/MAC48GX-update-abc123/mac48gx_9.0.0_amd64.deb";

    /* argv: absolute pkexec and apt-get, no shell */
    CHECK(update_linux_install_argv(good, 1, argv, 6) == 0);
    CHECK(argv[0] && strcmp(argv[0], "/usr/bin/pkexec") == 0);
    CHECK(argv[1] && strcmp(argv[1], "/usr/bin/apt-get") == 0);
    CHECK(argv[2] && strcmp(argv[2], "install") == 0);
    CHECK(argv[3] && strcmp(argv[3], "-y") == 0);
    CHECK(argv[4] && strcmp(argv[4], good) == 0);
    CHECK(argv[5] == NULL);
    for (int i = 0; i < 5; i++)
        CHECK(argv[i] && strcmp(argv[i], "/bin/sh") != 0 && strcmp(argv[i], "-c") != 0);

    /* rejects an unverified package and paths that aren't clean and absolute */
    CHECK(update_linux_install_argv(good, 0, argv, 6) != 0 && argv[0] == NULL);
    CHECK(update_linux_install_argv("mac48gx_9.0.0_amd64.deb", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("./mac48gx_9.0.0_amd64.deb", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("tmp/mac48gx_9.0.0_amd64.deb", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("/tmp/../etc/x.deb", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("/tmp/./x.deb", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("/tmp//x.deb", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("/tmp/x.deb/..", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("/tmp/x.deb\nrm", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv("/tmp/x.dmg", 1, argv, 6) != 0);
    CHECK(update_linux_install_argv(NULL, 1, argv, 6) != 0);
    CHECK(update_linux_install_argv(good, 1, argv, 5) != 0);
    /* shell characters in a file name are just characters: passed as one argument */
    CHECK(update_linux_install_argv("/tmp/a b;c$(d).deb", 1, argv, 6) == 0 &&
          strcmp(argv[4], "/tmp/a b;c$(d).deb") == 0);

    /* A signed release downloaded into a private folder */
    const char *asset = "mac48gx_9.0.0_amd64.deb";
    char h[65], sums[256], sig[1024], dir[600], deb[700], p[800], msg[1024];
    sha256_hex((const unsigned char *)"fake deb bytes", 14, h);
    snprintf(sums, sizeof(sums), "%s  %s\n", h, asset);
    make_minisig((const unsigned char *)sums, strlen(sums), "MAC48GX v9.0.0 SHA256SUMS", sig, sizeof(sig));
    char tmpl[] = "/tmp/mac48gx-linux-install-XXXXXX";
    CHECK(mkdtemp(tmpl) != NULL);
    snprintf(dir, sizeof(dir), "%s", tmpl);
    chmod(dir, 0700);
    snprintf(deb, sizeof(deb), "%s/%s", dir, asset);

    #define RESET_RELEASE() do { \
        write_file(dir, asset, "fake deb bytes", 14); chmod(deb, 0600); \
        write_file(dir, "SHA256SUMS", sums, strlen(sums)); \
        write_file(dir, "SHA256SUMS.minisig", sig, strlen(sig)); \
        fake_calls = 0; msg[0] = 0; } while (0)
    #define INSTALL(exe, pk, apt) update_linux_install_deb(dir, deb, "v9.0.0", asset, pub_b64, exe, pk, apt, \
                                                          fake_run, NULL, msg, sizeof(msg))
    const char *PK = "/bin/sh", *APT = "/bin/sh";   /* stand-ins that exist; never run */
    const char *EXE = "/usr/lib/mac48gx/MAC48GX";

    /* success: runs the argv, reports installed */
    RESET_RELEASE();
    fake_code = 0;
    CHECK(INSTALL(EXE, PK, APT) == INST_INSTALLED);
    CHECK(fake_calls == 1 && fake_argc == 5);
    CHECK(strcmp(fake_argv[0], "/usr/bin/pkexec") == 0 && strcmp(fake_argv[1], "/usr/bin/apt-get") == 0);
    CHECK(strcmp(fake_argv[4], deb) == 0);
    CHECK(strstr(msg, "is installed") != NULL && strstr(msg, "Restart") != NULL);

    /* canceled password prompt (126), not authorized (127), apt failure, couldn't start */
    RESET_RELEASE();
    fake_code = 126;
    CHECK(INSTALL(EXE, PK, APT) == INST_DONE && fake_calls == 1);
    CHECK(strstr(msg, "canceled") != NULL && strstr(msg, "sudo apt install ") != NULL && strstr(msg, deb) != NULL);
    CHECK(access(deb, F_OK) == 0);   /* kept for the manual install */
    RESET_RELEASE();
    fake_code = 127;
    CHECK(INSTALL(EXE, PK, APT) == INST_DONE);
    CHECK(strstr(msg, "Authorization") != NULL && strstr(msg, "sudo apt install ") != NULL);
    RESET_RELEASE();
    fake_code = 100;
    CHECK(INSTALL(EXE, PK, APT) == INST_DONE);
    CHECK(strstr(msg, "exit 100") != NULL && strstr(msg, "sudo apt install ") != NULL);
    RESET_RELEASE();
    fake_code = -1;
    CHECK(INSTALL(EXE, PK, APT) == INST_DONE);
    CHECK(strstr(msg, "couldn't be started") != NULL && strstr(msg, "sudo apt install ") != NULL);

    /* pkexec or apt-get missing: fallback without running anything */
    RESET_RELEASE();
    fake_code = 0;
    CHECK(INSTALL(EXE, "/nonexistent/pkexec", APT) == INST_DONE && fake_calls == 0);
    CHECK(strstr(msg, "pkexec or apt-get isn't available") != NULL && strstr(msg, "sudo apt install ") != NULL);
    CHECK(INSTALL(EXE, PK, "/nonexistent/apt-get") == INST_DONE && fake_calls == 0);

    /* not running from the .deb's install path: fallback, nothing run */
    RESET_RELEASE();
    CHECK(INSTALL("/srv/src/MAC48GX/macos/build/MAC48GX", PK, APT) == INST_DONE && fake_calls == 0);
    CHECK(strstr(msg, "wasn't installed from the .deb") != NULL && strstr(msg, "sudo apt install ") != NULL);
    CHECK(INSTALL("", PK, APT) == INST_DONE && fake_calls == 0);

    /* folder not private (0755): refused, nothing run */
    RESET_RELEASE();
    chmod(dir, 0755);
    CHECK(INSTALL(EXE, PK, APT) == INST_FAILED && fake_calls == 0);
    chmod(dir, 0700);

    /* package swapped after the download check: refused, nothing run */
    RESET_RELEASE();
    write_file(dir, asset, "evil deb bytes", 14);
    CHECK(INSTALL(EXE, PK, APT) == INST_FAILED && fake_calls == 0);
    CHECK(strstr(msg, "changed after it was verified") != NULL);

    /* signature for another release: refused */
    RESET_RELEASE();
    make_minisig((const unsigned char *)sums, strlen(sums), "MAC48GX v8.0.0 SHA256SUMS", sig, sizeof(sig));
    write_file(dir, "SHA256SUMS.minisig", sig, strlen(sig));
    CHECK(INSTALL(EXE, PK, APT) == INST_FAILED && fake_calls == 0);
    make_minisig((const unsigned char *)sums, strlen(sums), "MAC48GX v9.0.0 SHA256SUMS", sig, sizeof(sig));

    /* signed with another key: refused */
    RESET_RELEASE();
    CHECK(update_linux_install_deb(dir, deb, "v9.0.0", asset, UPDATE_SIGNING_PUBLIC_KEY, EXE, PK, APT,
                                   fake_run, NULL, msg, sizeof(msg)) == INST_FAILED && fake_calls == 0);

    /* a symlink in place of the package: refused */
    RESET_RELEASE();
    snprintf(p, sizeof(p), "%s/elsewhere.deb", dir);
    write_file(dir, "elsewhere.deb", "fake deb bytes", 14);
    unlink(deb);
    CHECK(symlink(p, deb) == 0);
    CHECK(INSTALL(EXE, PK, APT) == INST_FAILED && fake_calls == 0);

    snprintf(p, sizeof(p), "rm -rf '%s'", dir);
    CHECK(system(p) == 0);
    #undef RESET_RELEASE
    #undef INSTALL
}
#endif

static int cp_copy(const char *src, const char *dst)
{
    char cmd[2048];
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", src, dst);
    return system(cmd) == 0 ? 0 : -1;
}

static int failing_copy(const char *src, const char *dst)
{
    (void)src;
    mkdir(dst, 0700);   /* a partial copy */
    return -1;
}

static int copy_without_exe(const char *src, const char *dst)
{
    char cmd[2048];
    if (cp_copy(src, dst)) return -1;
    snprintf(cmd, sizeof(cmd), "rm '%s/Contents/MacOS/MAC48GX'", dst);
    return system(cmd) == 0 ? 0 : -1;
}

/* 1 if bundle/Contents/MacOS/MAC48GX starts with text */
static int file_has(const char *bundle, const char *text)
{
    char p[700], buf[16] = "";
    snprintf(p, sizeof(p), "%s/Contents/MacOS/MAC48GX", bundle);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
    fclose(f);
    return strncmp(buf, text, strlen(text)) == 0;
}

int main(void)
{
    size_t n;
    char out[65];

    /* SHA-256 known answers (FIPS 180-4) */
    sha256_hex((const unsigned char *)"abc", 3, out);
    CHECK(strcmp(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    sha256_hex((const unsigned char *)"", 0, out);
    CHECK(strcmp(out, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha256_hex((const unsigned char *)two, strlen(two), out);
    CHECK(strcmp(out, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);

    /* Real minisign output (fixtures from zwriter, made with minisign 0.12) */
    char *sums = slurp("tests/update/SHA256SUMS", &n);
    char *sig = slurp("tests/update/SHA256SUMS.minisig", NULL);
    CHECK(minisign_verify(TEST_PUB, (unsigned char *)sums, n, sig) == 0);
    sums[0] ^= 1;
    CHECK(minisign_verify(TEST_PUB, (unsigned char *)sums, n, sig) != 0);
    sums[0] ^= 1;
    CHECK(minisign_verify(UPDATE_SIGNING_PUBLIC_KEY, (unsigned char *)sums, n, sig) != 0);
    char *tc = strstr(sig, "timestamp:0");
    tc[10] = '1';
    CHECK(minisign_verify(TEST_PUB, (unsigned char *)sums, n, sig) != 0);
    CHECK(minisign_verify(TEST_PUB, (unsigned char *)sums, n, "garbage") != 0);
    free(sums); free(sig);
    sums = slurp("tests/update/SHA256SUMS.legacy", &n);
    sig = slurp("tests/update/SHA256SUMS.legacy.minisig", NULL);
    CHECK(minisign_verify(TEST_PUB, (unsigned char *)sums, n, sig) == 0);
    free(sums); free(sig);

    /* Embedded key is the shared release key DBC46B23C3AF0EF3 */
    CHECK(strcmp(UPDATE_SIGNING_PUBLIC_KEY, "RWTzDq/DI2vE2xMeF01QWTxP2lwwlxGL9M1UxQE4EFV5kVmTF84wwyi2") == 0);

    /* SHA256SUMS parsing */
    const char *list = "0000000000000000000000000000000000000000000000000000000000000000  a.dmg\n"
                       "ABCDEF0000000000000000000000000000000000000000000000000000000001 *MAC48GX-v1.1.0.dmg\r\n";
    CHECK(checksum_for(list, "MAC48GX-v1.1.0.dmg", out) == 0 && strncmp(out, "abcdef", 6) == 0);
    CHECK(checksum_for(list, "a.dm", out) != 0);

    /* URL policy */
    CHECK(update_url_trusted("https://github.com/sbj-ee/MAC48GX/releases/download/v1.1.0/SHA256SUMS"));
    CHECK(!update_url_trusted("http://github.com/sbj-ee/MAC48GX/releases/download/v1/x"));
    CHECK(!update_url_trusted("https://github.com/sbj-ee/MAC48GX/releases/download/v1/x;rm -rf ~"));
    CHECK(!update_url_trusted("https://github.com/sbj-ee/MAC48GX/releases/download/../../x"));
    CHECK(!update_url_trusted("https://evil.example/sbj-ee/MAC48GX/releases/download/v1/x"));

    char url[512];
    CHECK(release_asset_url(JSON, "SHA256SUMS", url, sizeof(url)) == 0 && strstr(url, "/SHA256SUMS") != NULL);
    CHECK(release_asset_url(JSON, "nothing.dmg", url, sizeof(url)) != 0);

    /* Real GitHub Releases API asset shape: nested "uploader" object containing
     * URI templates with '{' and '}' sits between "name" and "browser_download_url". */
    const char *gh_json =
        "{\"url\":\"https://api.github.com/repos/sbj-ee/MAC48GX/releases/1\","
        "\"tag_name\":\"v9.0.0\",\"name\":\"SHA256SUMS\","
        "\"author\":{\"login\":\"sbj-ee\",\"following_url\":\"https://api.github.com/users/sbj-ee/following{/other_user}\"},"
        "\"assets\":["
        "{\"name\":\"MAC48GX-v9.0.0.dmg\",\"label\":\"\","
        "\"uploader\":{\"login\":\"github-actions[bot]\",\"name\":\"SHA256SUMS\","
        "\"following_url\":\"https://api.github.com/users/github-actions%5Bbot%5D/following{/other_user}\","
        "\"gists_url\":\"https://api.github.com/users/github-actions%5Bbot%5D/gists{/gist_id}\"},"
        "\"size\":4363182,\"digest\":\"sha256:abc\","
        "\"browser_download_url\":\"https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/MAC48GX-v9.0.0.dmg\"},"
        "{\"name\":\"missing-url.dmg\",\"uploader\":{\"login\":\"bot\"}},"
        "{\"browser_download_url\":\"https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/SHA256SUMS\","
        "\"uploader\":{\"login\":\"bot\"},\"name\":\"SHA256SUMS\"},"
        "{\"name\":\"SHA256SUMS.minisig\",\"uploader\":{\"login\":\"bot\",\"url\":\"https://example.com/{a}\"},"
        "\"browser_download_url\":\"https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/SHA256SUMS.minisig\"},"
        "{\"name\":\"evil.dmg\",\"uploader\":{\"login\":\"bot\"},"
        "\"browser_download_url\":\"https://evil.example/sbj-ee/MAC48GX/releases/download/v9.0.0/evil.dmg\"}"
        "]}";
    CHECK(release_asset_url(gh_json, "MAC48GX-v9.0.0.dmg", url, sizeof(url)) == 0 &&
          strcmp(url, "https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/MAC48GX-v9.0.0.dmg") == 0);
    CHECK(release_asset_url(gh_json, "SHA256SUMS", url, sizeof(url)) == 0 &&
          strcmp(url, "https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/SHA256SUMS") == 0);
    CHECK(release_asset_url(gh_json, "SHA256SUMS.minisig", url, sizeof(url)) == 0 &&
          strcmp(url, "https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/SHA256SUMS.minisig") == 0);
    /* Must not steal the next asset's browser_download_url */
    CHECK(release_asset_url(gh_json, "missing-url.dmg", url, sizeof(url)) != 0);
    /* Must still enforce URL trust policy */
    CHECK(release_asset_url(gh_json, "evil.dmg", url, sizeof(url)) != 0);
    release_dmg_name("v1.1.0", url, sizeof(url));
    CHECK(strcmp(url, "MAC48GX-v1.1.0.dmg") == 0);
    CHECK(version_compare("v1.1.0", "v1.0.3") > 0);
    release_deb_name("v1.2.1", "amd64", url, sizeof(url));
    CHECK(strcmp(url, "mac48gx_1.2.1_amd64.deb") == 0);
    release_package_name("v1.2.1", url, sizeof(url));
#ifdef __APPLE__
    CHECK(strcmp(url, "MAC48GX-v1.2.1.dmg") == 0);
#else
    CHECK(strncmp(url, "mac48gx_1.2.1_", 14) == 0 && strstr(url, ".deb") != NULL);
#endif

    /* Whole download + verify flow against local files */
    crypto_ed25519_key_pair(sk, pk, (uint8_t[32]){42});
    unsigned char pkfile[42] = {'E', 'd'};
    memcpy(pkfile + 2, keyid, 8); memcpy(pkfile + 10, pk, 32);
    b64(pkfile, 42, pub_b64);
    char tmpl[] = "/tmp/mac48gx-update-test-XXXXXX";
    snprintf(srcdir, sizeof(srcdir), "%s", mkdtemp(tmpl));
    char dl[] = "/tmp/mac48gx-update-dl-XXXXXX";
    mkdtemp(dl);
    char path[1024], err[512];

    setup_release("fake dmg bytes", "fake dmg bytes", 1);
    CHECK(update_download_verified(JSON, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) == 0);
    CHECK(update_download_verified(gh_json, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) == 0);
    CHECK(access(path, F_OK) == 0);
    unlink(path);

    setup_release("tampered dmg", "fake dmg bytes", 1);
    CHECK(update_download_verified(JSON, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);
    CHECK(strstr(err, "does not match") != NULL);
    char left[1024];
    snprintf(left, sizeof(left), "%s/MAC48GX-v9.0.0.dmg", dl);
    CHECK(access(left, F_OK) != 0);   /* nothing left to open */

    setup_release("fake dmg bytes", "fake dmg bytes", 0);
    CHECK(update_download_verified(JSON, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);
    CHECK(strstr(err, "signature") != NULL);

    setup_release("fake dmg bytes", "fake dmg bytes", 1);
    CHECK(update_download_verified(JSON, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, UPDATE_SIGNING_PUBLIC_KEY, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);

    const char *unsigned_json = "{\"tag_name\":\"v9.0.0\",\"assets\":[{\"name\":\"MAC48GX-v9.0.0.dmg\",\"browser_download_url\":\"https://github.com/sbj-ee/MAC48GX/releases/download/v9.0.0/MAC48GX-v9.0.0.dmg\"}]}";
    CHECK(update_download_verified(unsigned_json, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);

    /* The signature must name this release (release.yml signs with
     * -t "MAC48GX <tag> SHA256SUMS"): a valid signature for another tag fails. */
    sign_comment = "MAC48GX v8.0.0 SHA256SUMS";
    setup_release("fake dmg bytes", "fake dmg bytes", 1);
    CHECK(update_download_verified(JSON, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);
    CHECK(strstr(err, "different release") != NULL);
    sign_comment = "timestamp:0 file:SHA256SUMS hashed";   /* minisign's default */
    setup_release("fake dmg bytes", "fake dmg bytes", 1);
    CHECK(update_download_verified(JSON, "v9.0.0", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);
    sign_comment = "MAC48GX v9.0.0 SHA256SUMS";
    {
        char tc[256];
        setup_release("fake dmg bytes", "fake dmg bytes", 1);
        char sp[600];
        snprintf(sp, sizeof(sp), "%s/SHA256SUMS.minisig", srcdir);
        char *sg = slurp(sp, NULL);
        CHECK(sg && minisign_trusted_comment(sg, tc, sizeof(tc)) == 0 && strcmp(tc, "MAC48GX v9.0.0 SHA256SUMS") == 0);
        CHECK(minisign_trusted_comment("untrusted comment: x\nAAAA\n", tc, sizeof(tc)) != 0);
        free(sg);
    }

    /* No downgrades or reinstalls (APP_VERSION is "test" = 0.0.0 here), and
     * only tags that look like versions. */
    CHECK(update_download_verified(JSON, "v0.0.0", "MAC48GX-v0.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);
    CHECK(strstr(err, "not newer") != NULL);
    CHECK(update_tag_valid("v9.0.0"));
    CHECK(update_tag_valid("v1.2.0-rc.1"));
    CHECK(!update_tag_valid("9.0.0"));
    CHECK(!update_tag_valid("v9.0.0/../x"));
    CHECK(!update_tag_valid("v9;rm"));
    CHECK(!update_tag_valid("v"));
    CHECK(update_download_verified(JSON, "v9.0.0/../../x", "MAC48GX-v9.0.0.dmg", dl, pub_b64, fake_fetch, path, sizeof(path), err, sizeof(err)) != 0);

    /* Replacing the app bundle (the hdiutil/ditto parts run only on macOS;
     * the swap and rollback are tested here with cp -R). */
    {
        char root[] = "/tmp/mac48gx-bundle-test-XXXXXX";
        CHECK(mkdtemp(root) != NULL);
        char bundle[600], newapp[600], cmd[2048], p2[700];
        snprintf(bundle, sizeof(bundle), "%s/Applications/MAC48GX.app", root);
        snprintf(newapp, sizeof(newapp), "%s/mnt/MAC48GX.app", root);
        snprintf(cmd, sizeof(cmd),
                 "mkdir -p '%s/Contents/MacOS' '%s/Contents/MacOS' && echo old > '%s/Contents/MacOS/MAC48GX' && "
                 "echo new > '%s/Contents/MacOS/MAC48GX' && chmod +x '%s/Contents/MacOS/MAC48GX' '%s/Contents/MacOS/MAC48GX'",
                 bundle, newapp, bundle, newapp, bundle, newapp);
        CHECK(system(cmd) == 0);

        /* copy fails: original untouched, nothing left behind */
        CHECK(update_swap_bundle(newapp, bundle, failing_copy, err, sizeof(err)) != 0);
        CHECK(file_has(bundle, "old"));
        snprintf(p2, sizeof(p2), "%s.new", bundle);
        CHECK(access(p2, F_OK) != 0);

        /* new app without its executable: refused, original untouched */
        CHECK(update_swap_bundle(newapp, bundle, copy_without_exe, err, sizeof(err)) != 0);
        CHECK(strstr(err, "incomplete") != NULL);
        CHECK(file_has(bundle, "old"));
        CHECK(access(p2, F_OK) != 0);

        /* success: new app in place, .new and .old gone */
        CHECK(update_swap_bundle(newapp, bundle, cp_copy, err, sizeof(err)) == 0);
        CHECK(file_has(bundle, "new"));
        CHECK(access(p2, F_OK) != 0);
        snprintf(p2, sizeof(p2), "%s.old", bundle);
        CHECK(access(p2, F_OK) != 0);

        /* bundle can't be moved (missing): error, staged copy cleaned up */
        char gone[700];
        snprintf(gone, sizeof(gone), "%s/Elsewhere", root);
        mkdir(gone, 0700);
        snprintf(gone, sizeof(gone), "%s/Elsewhere/MAC48GX.app", root);
        CHECK(update_swap_bundle(newapp, gone, cp_copy, err, sizeof(err)) != 0);
        CHECK(strstr(err, "move the old") != NULL);
        snprintf(p2, sizeof(p2), "%s.new", gone);
        CHECK(access(p2, F_OK) != 0);

        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
        CHECK(system(cmd) == 0);
#ifndef __APPLE__
        CHECK(update_running_bundle(p2, sizeof(p2)) != 0);   /* never a bundle off macOS */
#endif
    }

    /* Release notes for the dialog: JSON unescaped, Markdown marks dropped */
    {
        char notes[512];
        CHECK(update_notes_from_json("{\"body\":\"## What's Changed\\r\\n* **Fix** paste by @x\\n\\nCaf\\u00e9 \\\"ok\\\"\\n\\n\"}",
                                     notes, sizeof(notes)) == 0);
        CHECK(strcmp(notes, "What's Changed\n* Fix paste by @x\n\nCaf\xc3\xa9 \"ok\"") == 0);
        CHECK(update_notes_from_json("{\"body\":null}", notes, sizeof(notes)) != 0);
        CHECK(update_notes_from_json("{\"tag_name\":\"v1\"}", notes, sizeof(notes)) != 0);
        /* too long: cut at a line, with an ellipsis */
        char small[40];
        CHECK(update_notes_from_json("{\"body\":\"line one\\nline two\\nline three is long\\nline four\"}",
                                     small, sizeof(small)) == 0);
        CHECK(strcmp(small, "line one\nline two\n\xe2\x80\xa6") == 0);
    }

    /* Check-at-startup preference */
    char home[] = "/tmp/mac48gx-home-XXXXXX";
    mkdtemp(home);
    setenv("HOME", home, 1);
    char d48[600];
    snprintf(d48, sizeof(d48), "%s/.droid48", home);
    mkdir(d48, 0700);
    CHECK(update_check_at_startup_enabled() == 1);
    update_set_check_at_startup(0);
    CHECK(update_check_at_startup_enabled() == 0);
    update_set_check_at_startup(1);
    CHECK(update_check_at_startup_enabled() == 1);

    /* At most one automatic check a day */
    long now = 1800000000L;
    CHECK(update_startup_check_due(now) == 1);             /* never checked */
    update_record_check(now);
    CHECK(update_startup_check_due(now + 60) == 0);
    CHECK(update_startup_check_due(now + UPDATE_CHECK_INTERVAL - 1) == 0);
    CHECK(update_startup_check_due(now + UPDATE_CHECK_INTERVAL) == 1);
    CHECK(update_startup_check_due(now - 3600) == 1);      /* clock went back */
    update_set_check_at_startup(0);
    CHECK(update_startup_check_due(now + 2 * UPDATE_CHECK_INTERVAL) == 0);
    update_set_check_at_startup(1);

    /* Skip This Version */
    CHECK(!update_is_skipped("v9.0.0"));
    update_skip_version("v9.0.0");
    CHECK(update_is_skipped("v9.0.0"));
    CHECK(!update_is_skipped("v9.0.1"));                   /* newer is offered again */

#ifndef __APPLE__
    linux_install_tests();
#endif

    printf("update tests: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
