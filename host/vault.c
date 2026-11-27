#include <errno.h>
#include <fcntl.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "purrkeyd.h"

#define SEC 4096
#define PROMPT_MS 130000

static const char *mg_err[] = {[MG_OK] = "ok",
                               [MG_DENIED] = "declined on the board",
                               [MG_BADARG] = "board rejected the request",
                               [MG_NOSESSION] = "session expired",
                               [MG_MAC] = "corrupted transfer",
                               [MG_TOOLATE] = "board was plugged in more than 10 s ago",
                               [MG_BUSY] = "board is busy",
                               [MG_FLASH] = "flash write failed",
                               [MG_GONE] = "passkey changed since it was listed"};
static const char *pr_err[] = {[PR_DECLINE] = "declined on the board", [PR_TIMEOUT] = "timed out on the board",
                               [PR_CANCEL] = "cancelled", [PR_BUSY] = "board prompt queue is full"};

static void abort_sig(int sig) {
    csend(P_MG_CANCEL, NULL, 0);
    _exit(3);
}

static void trap(void) {
    signal(SIGINT, abort_sig);
    signal(SIGTERM, abort_sig);
}

// one request in flight, anything else from the daemon (logs, tunes) gets skipped
static ssize_t mg(uint8_t type, const void *p, size_t n, uint8_t *b, int ms) {
    csend(type, p, n);
    ssize_t r;
    while ((r = crecv(b, PROTO_MAX + 1, ms)) > 0)
        if (P_MG_REPLY(b[0]))
            return r;
    return -1;
}

static int fail(const uint8_t *b, ssize_t n) {
    if (n < 0)
        return fprintf(stderr, "purrkey: no answer from board\n"), 1;
    if (b[0] == P_MG_RESULT && n == 1 + sizeof(cat_mg_result_t)) {
        cat_mg_result_t r;
        memcpy(&r, b + 1, sizeof r);
        const char *m = r.status == MG_DENIED && r.prompt < 5 && pr_err[r.prompt] ? pr_err[r.prompt]
                        : r.status < sizeof mg_err / sizeof *mg_err                ? mg_err[r.status]
                                                                                   : "unknown error";
        return fprintf(stderr, "purrkey: %s\n", m), 1;
    }
    return fprintf(stderr, "purrkey: unexpected reply 0x%02x\n", b[0]), 1;
}

static bool ok_result(const uint8_t *b, ssize_t n) {
    return n == 1 + sizeof(cat_mg_result_t) && b[0] == P_MG_RESULT && b[1] == MG_OK;
}

typedef struct {
    cat_pk_item_t it;
    char rp[65], name[64], disp[64];
} pk_t;

static int pk_fetch(pk_t *out, int max) {
    uint8_t b[PROTO_MAX + 1];
    int n = 0;
    uint16_t from = 0;
    for (;;) {
        ssize_t r = mg(P_PK_LIST, &from, sizeof from, b, 3000);
        if (r > 0 && b[0] == P_PK_END)
            return n;
        if (r < (ssize_t)(1 + offsetof(cat_pk_item_t, text)) || b[0] != P_PK_ITEM)
            return fail(b, r), -1;
        pk_t *k = &out[n];
        memset(k, 0, sizeof *k);
        memcpy(&k->it, b + 1, r - 1);
        const char *t = k->it.text;
        memcpy(k->rp, t, k->it.rp_len), t += k->it.rp_len;
        memcpy(k->name, t, k->it.name_len), t += k->it.name_len;
        memcpy(k->disp, t, k->it.disp_len);
        from = k->it.idx + 1;
        if (++n == max)
            return n;
    }
}

static void clean(char *s) {
    for (; *s; s++)
        if (*s == '\t' || *s == '\n' || *s == '\r')
            *s = ' ';
}

static int pk_delete(int idx) {
    static pk_t k[256];
    int n = pk_fetch(k, 256);
    if (n < 0)
        return 1;
    for (int i = 0; i < n; i++)
        if (k[i].it.idx == idx) {
            cat_pk_delete_t q = {.idx = idx};
            memcpy(q.id8, k[i].it.id8, 8);
            fprintf(stderr, "press the button on the board to delete %s %s\n", k[i].rp, k[i].name);
            trap();
            uint8_t b[PROTO_MAX + 1];
            ssize_t r = mg(P_PK_DELETE, &q, sizeof q, b, PROMPT_MS);
            if (!ok_result(b, r))
                return fail(b, r);
            return puts("deleted"), 0;
        }
    return fprintf(stderr, "purrkey: no passkey %d\n", idx), 1;
}

int passkeys_cmd(int argc, char **argv) {
    static pk_t k[256];
    bool tsv = argc == 2 && !strcmp(argv[1], "-t");
    if (argc == 3 && !strcmp(argv[1], "delete")) {
        char *end;
        long idx = strtol(argv[2], &end, 10);
        if (*end || idx < 0 || idx > 255)
            return usage();
        return pk_delete(idx);
    }
    if (argc == 2 && !strcmp(argv[1], "pick")) {
        execlp("purrkey-pick", "purrkey-pick", (char *)NULL);
        return fprintf(stderr, "purrkey: purrkey-pick: %s\n", strerror(errno)), 1;
    }
    if (argc > 1 && !tsv)
        return usage();
    int n = pk_fetch(k, 256);
    if (n < 0)
        return 1;
    int w = 4;
    for (int i = 0; i < n; i++) {
        clean(k[i].rp), clean(k[i].name), clean(k[i].disp);
        int l = strlen(k[i].rp);
        w = l > w ? l : w;
    }
    for (int i = 0; i < n; i++) {
        if (tsv)
            printf("%u\t%s\t%s\t%s\n", k[i].it.idx, k[i].rp, k[i].name, k[i].disp);
        else
            printf("%3u  %-*s  %s%s%s%s\n", k[i].it.idx, w, k[i].rp, k[i].name, *k[i].disp ? "  (" : "", k[i].disp,
                   *k[i].disp ? ")" : "");
    }
    if (!n && !tsv)
        fputs("no passkeys on the board\n", stderr);
    return 0;
}

typedef struct {
    EVP_PKEY *key;
    uint8_t pub[64], ek[32], mk[32];
} chan_t;

static bool chan_new(chan_t *c) {
    c->key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    uint8_t raw[65];
    size_t n = sizeof raw;
    if (!c->key || !EVP_PKEY_get_octet_string_param(c->key, OSSL_PKEY_PARAM_PUB_KEY, raw, sizeof raw, &n) || n != 65)
        return false;
    memcpy(c->pub, raw + 1, 64);
    return true;
}

static bool hkdf(const uint8_t z[32], const char *info, uint8_t out[32]) {
    static const uint8_t salt[32];
    EVP_KDF *k = EVP_KDF_fetch(NULL, "HKDF", NULL);
    EVP_KDF_CTX *x = k ? EVP_KDF_CTX_new(k) : NULL;
    OSSL_PARAM p[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, "SHA256", 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)z, 32),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)salt, 32),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)info, strlen(info)),
        OSSL_PARAM_construct_end(),
    };
    bool ok = x && EVP_KDF_derive(x, out, 32, p) > 0;
    EVP_KDF_CTX_free(x);
    EVP_KDF_free(k);
    return ok;
}

static bool chan_open(chan_t *c, const uint8_t peer[64], const char *enc, const char *mac) {
    uint8_t raw[65] = {4}, z[32];
    memcpy(raw + 1, peer, 64);
    OSSL_PARAM p[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, "P-256", 0),
        OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, raw, sizeof raw),
        OSSL_PARAM_construct_end(),
    };
    EVP_PKEY_CTX *fc = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
    EVP_PKEY *pk = NULL;
    bool ok = fc && EVP_PKEY_fromdata_init(fc) > 0 && EVP_PKEY_fromdata(fc, &pk, EVP_PKEY_PUBLIC_KEY, p) > 0;
    EVP_PKEY_CTX_free(fc);
    EVP_PKEY_CTX *dc = ok ? EVP_PKEY_CTX_new(c->key, NULL) : NULL;
    size_t zn = sizeof z;
    ok = dc && EVP_PKEY_derive_init(dc) > 0 && EVP_PKEY_derive_set_peer(dc, pk) > 0 && EVP_PKEY_derive(dc, z, &zn) > 0 &&
         zn == 32;
    EVP_PKEY_CTX_free(dc);
    EVP_PKEY_free(pk);
    ok = ok && hkdf(z, enc, c->ek) && hkdf(z, mac, c->mk);
    OPENSSL_cleanse(z, sizeof z);
    return ok;
}

static void chan_free(chan_t *c) {
    EVP_PKEY_free(c->key);
    OPENSSL_cleanse(c, sizeof *c);
}

static bool ctr(const chan_t *c, uint16_t chunk, const uint8_t *in, uint8_t *out) {
    uint8_t iv[16] = {0};
    uint32_t n = (uint32_t)chunk * (BK_CHUNK / 16);
    iv[12] = n >> 24, iv[13] = n >> 16, iv[14] = n >> 8, iv[15] = n;
    EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new();
    int l;
    bool ok = x && EVP_EncryptInit_ex(x, EVP_aes_256_ctr(), NULL, c->ek, iv) && EVP_EncryptUpdate(x, out, &l, in, BK_CHUNK);
    EVP_CIPHER_CTX_free(x);
    return ok;
}

static void chunk_mac(const chan_t *c, uint16_t chunk, const uint8_t *ct, uint8_t mac[16]) {
    uint8_t m[BK_CHUNK + 2], d[32];
    unsigned dn;
    m[0] = chunk, m[1] = chunk >> 8;
    memcpy(m + 2, ct, BK_CHUNK);
    HMAC(EVP_sha256(), c->mk, 32, m, sizeof m, d, &dn);
    memcpy(mac, d, 16);
}

// plaintext file: "PKBK" 1 nsec, then nsec x (sector byte + 4096 bytes), then sha256 of all that
#define FILE_MAX (6 + 64 * (1 + SEC) + 32)

static int gpg(char *const argv[], int in_fd, int out_fd) {
    pid_t p = fork();
    if (p < 0)
        return -1;
    if (!p) {
        if (in_fd >= 0)
            dup2(in_fd, 0), close(in_fd);
        if (out_fd >= 0)
            dup2(out_fd, 1), close(out_fd);
        execvp("gpg", argv);
        _exit(127);
    }
    if (in_fd >= 0)
        close(in_fd);
    if (out_fd >= 0)
        close(out_fd);
    int st;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR)
        ;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool write_all(int f, const uint8_t *p, size_t n) {
    while (n) {
        ssize_t w = write(f, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        p += w, n -= w;
    }
    return true;
}

int backup_cmd(int argc, char **argv) {
    const char *outp = NULL;
    char def[512];
    if (argc == 3 && !strcmp(argv[1], "-o"))
        outp = argv[2];
    else if (argc != 1)
        return usage();
    if (!outp) {
        const char *home = getenv("HOME");
        char dir[400];
        snprintf(dir, sizeof dir, "%s/.local/share/purrkey", home ? home : ".");
        mkdir(dir, 0700);
        time_t t = time(NULL);
        char ts[32];
        strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", localtime(&t));
        snprintf(def, sizeof def, "%s/backup-%s.gpg", dir, ts);
        outp = def;
    }
    bool to_stdout = !strcmp(outp, "-");
    if (to_stdout && isatty(1))
        return fprintf(stderr, "purrkey: refusing to write a backup to a terminal\n"), 1;
    if (!to_stdout && !access(outp, F_OK))
        return fprintf(stderr, "purrkey: %s already exists\n", outp), 1;

    chan_t c = {0};
    if (!chan_new(&c))
        return fprintf(stderr, "purrkey: key generation failed\n"), 1;
    fputs("hold the button on the board to allow the backup\n", stderr);
    trap();
    uint8_t b[PROTO_MAX + 1];
    ssize_t r = mg(P_BK_BEGIN, c.pub, 64, b, PROMPT_MS);
    if (r != 1 + sizeof(cat_bk_key_t) || b[0] != P_BK_KEY)
        return chan_free(&c), fail(b, r);
    cat_bk_key_t k;
    memcpy(&k, b + 1, sizeof k);
    if (!chan_open(&c, k.pub, "purrkey backup enc", "purrkey backup mac"))
        return chan_free(&c), mg(P_BK_END, NULL, 0, b, 3000), fprintf(stderr, "purrkey: key exchange failed\n"), 1;

    uint8_t *buf = malloc(FILE_MAX);
    if (!buf)
        return 1;
    size_t n = 6;
    memcpy(buf, "PKBK\1", 5);
    int nsec = 0;
    for (int s = 0; s < 64; s++) {
        if (!(k.sectors >> s & 1))
            continue;
        buf[n++] = s;
        for (int i = 0; i < BK_CHUNKS_PER_SEC; i++) {
            uint16_t ch = s * BK_CHUNKS_PER_SEC + i;
            r = mg(P_BK_READ, &ch, sizeof ch, b, 5000);
            cat_bk_data_t d;
            uint8_t mac[16];
            if (r != 1 + sizeof d || b[0] != P_BK_DATA) {
                OPENSSL_cleanse(buf, FILE_MAX);
                return chan_free(&c), fail(b, r);
            }
            memcpy(&d, b + 1, sizeof d);
            chunk_mac(&c, ch, d.ct, mac);
            if (d.chunk != ch || CRYPTO_memcmp(mac, d.mac, 16) || !ctr(&c, ch, d.ct, buf + n)) {
                OPENSSL_cleanse(buf, FILE_MAX);
                mg(P_BK_END, NULL, 0, b, 3000);
                return chan_free(&c), fprintf(stderr, "purrkey: corrupted transfer\n"), 1;
            }
            n += BK_CHUNK;
        }
        nsec++;
    }
    mg(P_BK_END, NULL, 0, b, 3000);
    chan_free(&c);
    buf[5] = nsec;
    SHA256(buf, n, buf + n);
    n += 32;

    int pfd[2];
    if (pipe(pfd) < 0)
        return OPENSSL_cleanse(buf, FILE_MAX), 1;
    int of = -1;
    if (!to_stdout && (of = open(outp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) < 0)
        return OPENSSL_cleanse(buf, FILE_MAX), fprintf(stderr, "purrkey: %s: %s\n", outp, strerror(errno)), 1;
    pid_t w = fork();
    if (!w) {
        close(pfd[0]);
        bool ok = write_all(pfd[1], buf, n);
        OPENSSL_cleanse(buf, FILE_MAX);
        _exit(!ok);
    }
    close(pfd[1]);
    OPENSSL_cleanse(buf, FILE_MAX);
    char *ga[] = {"gpg", "--quiet", "--encrypt", "--default-recipient-self", NULL};
    int st = gpg(ga, pfd[0], of);
    waitpid(w, NULL, 0);
    if (st) {
        if (!to_stdout)
            unlink(outp);
        return fprintf(stderr, "purrkey: gpg failed\n"), 1;
    }
    fprintf(stderr, "backed up %d sectors to %s\n", nsec, to_stdout ? "stdout" : outp);
    return 0;
}

static int board_uptime(void) {
    uint8_t b[PROTO_MAX + 1];
    csend(P_HELLO, NULL, 0);
    ssize_t r;
    while ((r = crecv(b, sizeof b, 400)) > 0)
        if (b[0] == P_INFO && r == 1 + sizeof(cat_info_t)) {
            cat_info_t i;
            memcpy(&i, b + 1, sizeof i);
            return i.uptime_ms;
        }
    return -1;
}

int restore_cmd(int argc, char **argv) {
    if (argc != 2)
        return usage();
    int pfd[2];
    if (pipe(pfd) < 0)
        return 1;
    uint8_t *buf = malloc(FILE_MAX);
    if (!buf)
        return 1;
    pid_t p = fork();
    if (!p) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        execlp("gpg", "gpg", "--quiet", "--decrypt", argv[1], (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    size_t n = 0;
    ssize_t r;
    while (n < FILE_MAX && (r = read(pfd[0], buf + n, FILE_MAX - n)) != 0)
        if (r > 0)
            n += r;
        else if (errno != EINTR)
            break;
    close(pfd[0]);
    int st;
    waitpid(p, &st, 0);
    uint8_t h[32];
    if (!WIFEXITED(st) || WEXITSTATUS(st))
        return OPENSSL_cleanse(buf, FILE_MAX), fprintf(stderr, "purrkey: gpg failed\n"), 1;
    if (n < 38 || memcmp(buf, "PKBK\1", 5) || n != 6 + buf[5] * (1u + SEC) + 32 || (SHA256(buf, n - 32, h), memcmp(h, buf + n - 32, 32)))
        return OPENSSL_cleanse(buf, FILE_MAX), fprintf(stderr, "purrkey: not a purrkey backup\n"), 1;
    int nsec = buf[5];
    bool master = false;
    for (int i = 0; i < nsec; i++)
        master |= buf[6 + i * (1 + SEC)] == 0;
    if (!master)
        return OPENSSL_cleanse(buf, FILE_MAX), fprintf(stderr, "purrkey: backup has no master secret\n"), 1;

    int up = board_uptime();
    if (up < 0 || up > 7000) {
        fputs("unplug the board and plug it back in\n", stderr);
        time_t until = time(NULL) + 120;
        while ((up < 0 || up > 7000) && time(NULL) < until) {
            usleep(300000);
            up = board_uptime();
        }
        if (up < 0 || up > 7000)
            return OPENSSL_cleanse(buf, FILE_MAX), fprintf(stderr, "purrkey: board did not come back\n"), 1;
    }
    chan_t c = {0};
    if (!chan_new(&c))
        return OPENSSL_cleanse(buf, FILE_MAX), fprintf(stderr, "purrkey: key generation failed\n"), 1;
    fputs("hold the button on the board for 3 s to replace everything on it\n", stderr);
    trap();
    uint8_t b[PROTO_MAX + 1];
    r = mg(P_RS_BEGIN, c.pub, 64, b, PROMPT_MS);
    if (r != 1 + sizeof(cat_bk_key_t) || b[0] != P_BK_KEY)
        return OPENSSL_cleanse(buf, FILE_MAX), chan_free(&c), fail(b, r);
    cat_bk_key_t k;
    memcpy(&k, b + 1, sizeof k);
    if (!chan_open(&c, k.pub, "purrkey restore enc", "purrkey restore mac"))
        return OPENSSL_cleanse(buf, FILE_MAX), chan_free(&c), fprintf(stderr, "purrkey: key exchange failed\n"), 1;
    signal(SIGINT, SIG_IGN);
    fputs("restoring, keep the board plugged in\n", stderr);
    for (int i = 0; i < nsec; i++) {
        const uint8_t *sp = buf + 6 + i * (1 + SEC);
        for (int j = 0; j < BK_CHUNKS_PER_SEC; j++) {
            cat_bk_data_t d = {.chunk = sp[0] * BK_CHUNKS_PER_SEC + j};
            ctr(&c, d.chunk, sp + 1 + j * BK_CHUNK, d.ct);
            chunk_mac(&c, d.chunk, d.ct, d.mac);
            r = mg(P_RS_WRITE, &d, sizeof d, b, 10000);
            if (!ok_result(b, r))
                return OPENSSL_cleanse(buf, FILE_MAX), chan_free(&c), fail(b, r);
        }
    }
    OPENSSL_cleanse(buf, FILE_MAX);
    chan_free(&c);
    r = mg(P_RS_END, NULL, 0, b, 10000);
    if (!ok_result(b, r))
        return fail(b, r);
    fprintf(stderr, "restored %d sectors\n", nsec);
    return 0;
}

static const char *to_err(const uint8_t *b, ssize_t n) {
    if (n == 1 + sizeof(cat_mg_result_t) && b[0] == P_MG_RESULT && b[1] == MG_NOTIME)
        return "board has no time yet, is purrkeyd running?";
    return NULL;
}

typedef struct {
    cat_to_item_t it;
    char issuer[TOTP_ISSUER + 1], name[TOTP_NAME + 1];
} to_t;

static int to_fetch(to_t *out, int max) {
    uint8_t b[PROTO_MAX + 1];
    int n = 0;
    uint8_t from = 0;
    for (;;) {
        ssize_t r = mg(P_TO_LIST, &from, 1, b, 3000);
        if (r > 0 && b[0] == P_TO_LAST)
            return n;
        if (r < (ssize_t)(1 + offsetof(cat_to_item_t, text)) || b[0] != P_TO_ITEM)
            return fail(b, r), -1;
        to_t *k = &out[n];
        memset(k, 0, sizeof *k);
        memcpy(&k->it, b + 1, r - 1);
        memcpy(k->issuer, k->it.text, k->it.issuer_len);
        memcpy(k->name, k->it.text + k->it.issuer_len, k->it.name_len);
        clean(k->issuer), clean(k->name);
        from = k->it.idx + 1;
        if (++n == max || from == TOTP_SLOTS)
            return n;
    }
}

static const to_t *to_find(to_t *k, int n, int idx) {
    for (int i = 0; i < n; i++)
        if (k[i].it.idx == idx)
            return &k[i];
    return NULL;
}

static int to_code(int idx) {
    static to_t k[TOTP_SLOTS];
    int n = to_fetch(k, TOTP_SLOTS);
    if (n < 0)
        return 1;
    const to_t *t = to_find(k, n, idx);
    if (!t)
        return fprintf(stderr, "purrkey: no totp account %d\n", idx), 1;
    cat_to_ref_t q = {t->it.idx, t->it.tag};
    fprintf(stderr, "press the button on the board for %s%s%s\n", t->issuer, *t->issuer && *t->name ? ": " : "", t->name);
    trap();
    uint8_t b[PROTO_MAX + 1];
    ssize_t r = mg(P_TO_CODE, &q, sizeof q, b, PROMPT_MS);
    if (r != 1 + sizeof(cat_to_value_t) || b[0] != P_TO_VALUE) {
        const char *e = to_err(b, r);
        return e ? fprintf(stderr, "purrkey: %s\n", e), 1 : fail(b, r);
    }
    cat_to_value_t v;
    memcpy(&v, b + 1, sizeof v);
    OPENSSL_cleanse(b, sizeof b);
    printf("%0*u\n", v.digits, v.code);
    fflush(stdout);
    OPENSSL_cleanse(&v, sizeof v);
    return 0;
}

static int to_delete(int idx) {
    static to_t k[TOTP_SLOTS];
    int n = to_fetch(k, TOTP_SLOTS);
    if (n < 0)
        return 1;
    const to_t *t = to_find(k, n, idx);
    if (!t)
        return fprintf(stderr, "purrkey: no totp account %d\n", idx), 1;
    cat_to_ref_t q = {t->it.idx, t->it.tag};
    fprintf(stderr, "press the button on the board to delete %s%s%s\n", t->issuer, *t->issuer && *t->name ? ": " : "",
            t->name);
    trap();
    uint8_t b[PROTO_MAX + 1];
    ssize_t r = mg(P_TO_DELETE, &q, sizeof q, b, PROMPT_MS);
    if (!ok_result(b, r))
        return fail(b, r);
    return puts("deleted"), 0;
}

static int unhex(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

static size_t urldec(const char *s, size_t n, char *out) {
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n && unhex(s[i + 1]) >= 0 && unhex(s[i + 2]) >= 0) {
            out[o++] = unhex(s[i + 1]) << 4 | unhex(s[i + 2]);
            i += 2;
        } else {
            out[o++] = s[i] == '+' ? ' ' : s[i];
        }
    }
    out[o] = 0;
    return o;
}

static long b64dec(const char *s, size_t n, uint8_t *out) {
    uint32_t acc = 0;
    int bits = 0;
    long o = 0;
    for (size_t i = 0; i < n; i++) {
        int c = s[i], v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
                        : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : c == '=' ? -2 : -1;
        if (v == -2)
            break;
        if (v < 0)
            return -1;
        acc = acc << 6 | v, bits += 6;
        if (bits >= 8)
            out[o++] = acc >> (bits -= 8);
    }
    return o;
}

static long b32dec(const char *s, size_t n, uint8_t *out, size_t max) {
    uint32_t acc = 0;
    int bits = 0;
    long o = 0;
    for (size_t i = 0; i < n; i++) {
        int c = s[i] & ~32, v = c >= 'A' && c <= 'Z' ? c - 'A' : s[i] >= '2' && s[i] <= '7' ? s[i] - '2' + 26 : -1;
        if (s[i] == '=' || s[i] == ' ')
            continue;
        if (v < 0 || (size_t)o >= max)
            return -1;
        acc = acc << 5 | v, bits += 5;
        if (bits >= 8)
            out[o++] = acc >> (bits -= 8);
    }
    return o;
}

static bool pb_varint(const uint8_t **p, const uint8_t *e, uint64_t *v) {
    *v = 0;
    for (int s = 0; *p < e && s < 64; s += 7) {
        uint8_t b = *(*p)++;
        *v |= (uint64_t)(b & 0x7f) << s;
        if (!(b & 0x80))
            return true;
    }
    return false;
}

typedef struct {
    totp_rec_t r[TOTP_SLOTS * 4];
    int n, hotp, bad, long_secret, cut;
} imp_t;

static void imp_put(imp_t *m, int algo, int digits, int period, const uint8_t *sec, size_t sn, const char *issuer,
                    size_t in, const char *name, size_t nn) {
    if (in && nn > in && !memcmp(name, issuer, in) && name[in] == ':') {
        name += in + 1, nn -= in + 1;
        while (nn && *name == ' ')
            name++, nn--;
    }
    if (!sn || algo < TA_SHA1 || algo > TA_SHA512 || digits < 6 || digits > 8 || period < 1 || period > 255) {
        m->bad++;
        return;
    }
    if (sn > TOTP_SECRET) {
        m->long_secret++;
        return;
    }
    if (m->n == (int)(sizeof m->r / sizeof *m->r))
        return;
    totp_rec_t *r = &m->r[m->n++];
    memset(r, 0, sizeof *r);
    r->used = 1, r->algo = algo, r->digits = digits, r->period = period, r->secret_len = sn;
    memcpy(r->secret, sec, sn);
    if (in > TOTP_ISSUER || nn > TOTP_NAME)
        m->cut++;
    r->issuer_len = in > TOTP_ISSUER ? TOTP_ISSUER : in;
    r->name_len = nn > TOTP_NAME ? TOTP_NAME : nn;
    memcpy(r->issuer, issuer, r->issuer_len);
    memcpy(r->name, name, r->name_len);
}

static void imp_migration(imp_t *m, const uint8_t *b, size_t n) {
    const uint8_t *p = b, *e = b + n;
    uint64_t k, l;
    while (p < e && pb_varint(&p, e, &k)) {
        if ((k & 7) == 0) {
            if (!pb_varint(&p, e, &l))
                return;
            continue;
        }
        if ((k & 7) != 2 || !pb_varint(&p, e, &l) || l > (uint64_t)(e - p))
            return;
        if (k >> 3 == 1) {
            const uint8_t *q = p, *qe = p + l, *sec = NULL;
            const char *name = "", *issuer = "";
            size_t sn = 0, nn = 0, in = 0;
            uint64_t algo = 0, dig = 0, type = 0, f, fl;
            while (q < qe && pb_varint(&q, qe, &f)) {
                if ((f & 7) == 0) {
                    if (!pb_varint(&q, qe, &fl))
                        break;
                    if (f >> 3 == 4)
                        algo = fl;
                    else if (f >> 3 == 5)
                        dig = fl;
                    else if (f >> 3 == 6)
                        type = fl;
                } else if ((f & 7) == 2 && pb_varint(&q, qe, &fl) && fl <= (uint64_t)(qe - q)) {
                    if (f >> 3 == 1)
                        sec = q, sn = fl;
                    else if (f >> 3 == 2)
                        name = (const char *)q, nn = fl;
                    else if (f >> 3 == 3)
                        issuer = (const char *)q, in = fl;
                    q += fl;
                } else {
                    break;
                }
            }
            if (type == 1)
                m->hotp++;
            else
                imp_put(m, algo == 0 ? 1 : algo, dig == 2 ? 8 : 6, 30, sec, sn, issuer, in, name, nn);
        }
        p += l;
    }
}

static bool param(const char *q, size_t qn, const char *key, const char **v, size_t *vn) {
    size_t kl = strlen(key);
    for (size_t i = 0; i < qn;) {
        size_t j = i;
        while (j < qn && q[j] != '&')
            j++;
        if (j - i > kl && !strncasecmp(q + i, key, kl) && q[i + kl] == '=') {
            *v = q + i + kl + 1, *vn = j - i - kl - 1;
            return true;
        }
        i = j + 1;
    }
    return false;
}

static void imp_uri(imp_t *m, const char *u, size_t n) {
    static char dec[8192];
    static uint8_t bin[8192];
    const char *q = memchr(u, '?', n), *v;
    size_t qn = q ? n - (q - u) - 1 : 0, vn;
    if (q)
        q++;
    if (n > 20 && !strncmp(u, "otpauth-migration://", 20)) {
        if (!q || !param(q, qn, "data", &v, &vn) || vn >= sizeof dec)
            return (void)m->bad++;
        size_t dn = urldec(v, vn, dec);
        long bn = b64dec(dec, dn, bin);
        if (bn < 0)
            return (void)m->bad++;
        imp_migration(m, bin, bn);
        OPENSSL_cleanse(bin, sizeof bin);
        OPENSSL_cleanse(dec, sizeof dec);
        return;
    }
    if (n < 15 || strncmp(u, "otpauth://", 10))
        return;
    if (!strncasecmp(u + 10, "hotp/", 5))
        return (void)m->hotp++;
    if (strncasecmp(u + 10, "totp/", 5) || !q)
        return (void)m->bad++;
    char label[256], issuer[256], num[16];
    const char *ls = u + 15;
    size_t ln = urldec(ls, (q - 1) - ls < (long)sizeof label ? (size_t)((q - 1) - ls) : sizeof label - 1, label), in = 0;
    issuer[0] = 0;
    if (param(q, qn, "issuer", &v, &vn) && vn < sizeof issuer)
        in = urldec(v, vn, issuer);
    const char *name = label;
    size_t nn = ln;
    char *colon = memchr(label, ':', ln);
    if (colon) {
        if (!in)
            in = colon - label, memcpy(issuer, label, in), issuer[in] = 0;
        name = colon + 1, nn = ln - (colon + 1 - label);
        while (nn && *name == ' ')
            name++, nn--;
    }
    int algo = TA_SHA1, digits = 6, period = 30;
    if (param(q, qn, "algorithm", &v, &vn))
        algo = vn == 4 && !strncasecmp(v, "SHA1", 4) ? TA_SHA1 : vn == 6 && !strncasecmp(v, "SHA256", 6) ? TA_SHA256
               : vn == 6 && !strncasecmp(v, "SHA512", 6) ? TA_SHA512 : 0;
    if (param(q, qn, "digits", &v, &vn) && vn < sizeof num)
        memcpy(num, v, vn), num[vn] = 0, digits = atoi(num);
    if (param(q, qn, "period", &v, &vn) && vn < sizeof num)
        memcpy(num, v, vn), num[vn] = 0, period = atoi(num);
    uint8_t sec[128];
    long sn = param(q, qn, "secret", &v, &vn) && vn < sizeof dec ? b32dec(dec, urldec(v, vn, dec), sec, sizeof sec) : -1;
    if (sn <= 0)
        return (void)m->bad++;
    imp_put(m, algo, digits, period, sec, sn, issuer, in, name, nn);
    OPENSSL_cleanse(sec, sizeof sec);
    OPENSSL_cleanse(dec, sizeof dec);
}

static void imp_text(imp_t *m, const char *t, size_t n) {
    for (size_t i = 0; i < n;) {
        if (n - i > 10 && !strncmp(t + i, "otpauth", 7)) {
            size_t j = i;
            while (j < n && t[j] > ' ' && t[j] != '"' && t[j] != '\'' && t[j] != '<' && t[j] != '>')
                j++;
            imp_uri(m, t + i, j - i);
            i = j;
        } else {
            i++;
        }
    }
}

#define IMPORT_MAX (1 << 20)

static long read_input(const char *path, char *buf) {
    int f = open(path, O_RDONLY);
    if (f < 0)
        return fprintf(stderr, "purrkey: %s: %s\n", path, strerror(errno)), -1;
    char head[8] = {0};
    ssize_t h = read(f, head, sizeof head);
    close(f);
    int pfd[2];
    if (h < 0 || pipe(pfd) < 0)
        return -1;
    pid_t p = fork();
    if (!p) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        if (h >= 7 && !memcmp(head, "otpauth", 7))
            execlp("cat", "cat", path, (char *)NULL);
        else
            execlp("gpg", "gpg", "--quiet", "--decrypt", path, (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    long n = 0;
    ssize_t r;
    while (n < IMPORT_MAX - 1 && (r = read(pfd[0], buf + n, IMPORT_MAX - 1 - n)) != 0)
        if (r > 0)
            n += r;
        else if (errno != EINTR)
            break;
    close(pfd[0]);
    int st;
    waitpid(p, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st))
        return OPENSSL_cleanse(buf, n), fprintf(stderr, "purrkey: could not read %s\n", path), -1;
    buf[n] = 0;
    return n;
}

static void imp_notes(const imp_t *m) {
    if (m->hotp)
        fprintf(stderr, "skipping %d hotp account%s, the board only does totp\n", m->hotp, m->hotp > 1 ? "s" : "");
    if (m->long_secret)
        fprintf(stderr, "skipping %d account%s with a secret over %d bytes\n", m->long_secret, m->long_secret > 1 ? "s" : "",
                TOTP_SECRET);
    if (m->bad)
        fprintf(stderr, "skipping %d entr%s that could not be parsed\n", m->bad, m->bad > 1 ? "ies" : "y");
    if (m->cut)
        fprintf(stderr, "%d name%s cut to fit the board\n", m->cut, m->cut > 1 ? "s" : "");
}

static int imp_send(imp_t *m) {
    int rc = 1;
    if (!m->n) {
        fputs("purrkey: nothing to import\n", stderr);
        goto out;
    }
    chan_t c = {0};
    if (!chan_new(&c)) {
        fputs("purrkey: key generation failed\n", stderr);
        goto out;
    }
    fprintf(stderr, "hold the button on the board for 3 s to import %d account%s\n", m->n, m->n > 1 ? "s" : "");
    trap();
    uint8_t b[PROTO_MAX + 1];
    ssize_t r = mg(P_TO_BEGIN, c.pub, 64, b, PROMPT_MS);
    if (r != 1 + sizeof(cat_bk_key_t) || b[0] != P_BK_KEY) {
        chan_free(&c), fail(b, r);
        goto out;
    }
    cat_bk_key_t k;
    memcpy(&k, b + 1, sizeof k);
    if (!chan_open(&c, k.pub, "purrkey totp enc", "purrkey totp mac")) {
        chan_free(&c), fputs("purrkey: key exchange failed\n", stderr);
        goto out;
    }
    int sent = m->n > TOTP_SLOTS ? TOTP_SLOTS : m->n;
    for (int i = 0; i < sent; i++) {
        cat_bk_data_t d = {.chunk = i};
        ctr(&c, d.chunk, (const uint8_t *)&m->r[i], d.ct);
        chunk_mac(&c, d.chunk, d.ct, d.mac);
        r = mg(P_TO_WRITE, &d, sizeof d, b, 10000);
        if (!ok_result(b, r)) {
            csend(P_BK_END, NULL, 0);
            chan_free(&c), fail(b, r);
            goto out;
        }
    }
    chan_free(&c);
    r = mg(P_TO_END, NULL, 0, b, 10000);
    if (r != 1 + sizeof(cat_to_done_t) || b[0] != P_TO_DONE) {
        fail(b, r);
        goto out;
    }
    cat_to_done_t o;
    memcpy(&o, b + 1, sizeof o);
    printf("added %u, %u already on the board", o.added, o.skipped);
    if (o.full || m->n > sent)
        printf(", %d did not fit", o.full + m->n - sent);
    putchar('\n');
    rc = 0;
out:
    return rc;
}

static int to_import(const char *path) {
    char *buf = malloc(IMPORT_MAX);
    imp_t *m = calloc(1, sizeof *m);
    if (!buf || !m)
        return free(buf), free(m), 1;
    long n = read_input(path, buf);
    if (n >= 0) {
        imp_text(m, buf, n);
        OPENSSL_cleanse(buf, n);
    }
    free(buf);
    int rc = 1;
    if (n >= 0)
        imp_notes(m), rc = imp_send(m);
    OPENSSL_cleanse(m, sizeof *m);
    free(m);
    return rc;
}

enum { K_NONE, K_CHAR, K_ENTER, K_BS, K_ESC, K_CTRLV, K_PASTE, K_QUIT };

static struct termios tio_saved;
static bool tio_raw;
static char paste[65536];
static size_t paste_n;

static void tty_restore(void) {
    if (!tio_raw)
        return;
    fputs("\033[?2004l\033[?25h", stdout);
    fflush(stdout);
    tcsetattr(0, TCSAFLUSH, &tio_saved);
    tio_raw = false;
}

static bool tty_raw(void) {
    if (tcgetattr(0, &tio_saved) < 0)
        return false;
    struct termios t = tio_saved;
    t.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    t.c_iflag &= ~(IXON | ICRNL);
    t.c_cc[VMIN] = 1, t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSAFLUSH, &t) < 0)
        return false;
    tio_raw = true;
    atexit(tty_restore);
    fputs("\033[?2004h", stdout);
    fflush(stdout);
    return true;
}

static int rd1(int ms) {
    struct pollfd p = {0, POLLIN, 0};
    if (poll(&p, 1, ms) <= 0)
        return -1;
    unsigned char c;
    return read(0, &c, 1) == 1 ? c : -2;
}

static int key(int ms, int *ch) {
    int c = rd1(ms);
    if (c == -1)
        return K_NONE;
    if (c == -2 || c == 3 || c == 4)
        return K_QUIT;
    if (c == 0x16)
        return K_CTRLV;
    if (c == '\r' || c == '\n')
        return K_ENTER;
    if (c == 0x7f || c == 8)
        return K_BS;
    if (c >= 32 && c < 127)
        return *ch = c, K_CHAR;
    if (c != 0x1b)
        return K_NONE;
    int d = rd1(30);
    if (d == -1)
        return K_ESC;
    if (d != '[')
        return K_NONE;
    char seq[16];
    int n = 0, e;
    while (n < 15 && (e = rd1(30)) >= 0) {
        seq[n++] = e;
        if (e >= 0x40 && e <= 0x7e)
            break;
    }
    seq[n] = 0;
    if (strcmp(seq, "200~"))
        return K_NONE;
    char tail[6] = {0};
    paste_n = 0;
    while ((e = rd1(1000)) >= 0) {
        memmove(tail, tail + 1, 5), tail[5] = e;
        if (paste_n < sizeof paste - 1)
            paste[paste_n++] = e;
        if (!memcmp(tail, "\033[201~", 6)) {
            paste_n = paste_n >= 6 ? paste_n - 6 : 0;
            break;
        }
    }
    paste[paste_n] = 0;
    return K_PASTE;
}

static long run(char *const argv[], int out_fd, char *buf, size_t max) {
    int pfd[2] = {-1, -1};
    if (out_fd < 0 && pipe(pfd) < 0)
        return -1;
    pid_t p = fork();
    if (p < 0)
        return -1;
    if (!p) {
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0), dup2(nul, 2);
        dup2(out_fd >= 0 ? out_fd : pfd[1], 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    long n = 0;
    if (out_fd < 0) {
        close(pfd[1]);
        ssize_t r;
        while ((r = read(pfd[0], buf + n, max - 1 - n)) != 0)
            if (r > 0) {
                n += r;
                if ((size_t)n == max - 1)
                    break;
            } else if (errno != EINTR) {
                break;
            }
        close(pfd[0]);
        buf[n] = 0;
    }
    int st;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR)
        ;
    if (!WIFEXITED(st))
        return -1;
    if (WEXITSTATUS(st) == 127)
        return -127;
    return WEXITSTATUS(st) ? -1 : n;
}

static void say_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say_note(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fputs("\r\033[K  ", stdout);
    vprintf(fmt, a);
    putchar('\n');
    va_end(a);
}

static void from_image(imp_t *m, const char *path) {
    static char out[16384];
    char *argv[] = {"zbarimg", "--raw", "-q", (char *)path, NULL};
    long n = run(argv, -1, out, sizeof out);
    if (n == -127)
        return say_note("zbarimg is missing, install zbar");
    if (n <= 0)
        return say_note("no qr code found in the image");
    int before = m->n + m->hotp + m->bad + m->long_secret;
    imp_text(m, out, n);
    if (m->n + m->hotp + m->bad + m->long_secret == before)
        say_note("the qr code is not an otpauth link");
    OPENSSL_cleanse(out, sizeof out);
}

static bool is_image(const char *path) {
    unsigned char h[12] = {0};
    int f = open(path, O_RDONLY);
    if (f < 0)
        return false;
    ssize_t n = read(f, h, sizeof h);
    close(f);
    return n >= 4 && (!memcmp(h, "\x89PNG", 4) || (h[0] == 0xff && h[1] == 0xd8) || !memcmp(h, "GIF8", 4) ||
                      !memcmp(h, "BM", 2) || (n >= 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WEBP", 4)));
}

static void from_path(imp_t *m, const char *in) {
    char path[1024];
    size_t o = 0;
    const char *s = in, *e = in + strlen(in);
    while (s < e && (*s == ' ' || *s == '\'' || *s == '"'))
        s++;
    while (e > s && (e[-1] == ' ' || e[-1] == '\'' || e[-1] == '"' || e[-1] == '\n' || e[-1] == '\r'))
        e--;
    if (e - s > 7 && !strncmp(s, "file://", 7))
        s += 7;
    const char *home = getenv("HOME");
    if (s < e && *s == '~' && home)
        o = snprintf(path, sizeof path, "%s", home), s++;
    for (; s < e && o < sizeof path - 1; s++)
        if (*s == '\\' && s + 1 < e)
            path[o++] = *++s;
        else
            path[o++] = *s;
    path[o] = 0;
    char dec[1024];
    if (strchr(path, '%')) {
        urldec(path, o, dec);
        snprintf(path, sizeof path, "%s", dec);
    }
    if (access(path, R_OK))
        return say_note("can't read %s", path);
    if (is_image(path))
        return from_image(m, path);
    char *buf = malloc(IMPORT_MAX);
    if (!buf)
        return;
    long n = read_input(path, buf);
    if (n > 0) {
        imp_text(m, buf, n);
        OPENSSL_cleanse(buf, n);
    }
    free(buf);
}

static void from_clipboard(imp_t *m) {
    static char types[4096], text[65536];
    char *lt[] = {"wl-paste", "--list-types", NULL};
    long n = run(lt, -1, types, sizeof types);
    if (n == -127)
        return say_note("wl-paste is missing, install wl-clipboard");
    if (n <= 0)
        return say_note("the clipboard is empty");
    char img[64] = "", *l = strtok(types, "\n");
    bool uris = false, txt = false;
    for (; l; l = strtok(NULL, "\n")) {
        if (!strncmp(l, "image/", 6) && (!*img || !strcmp(l, "image/png")))
            snprintf(img, sizeof img, "%s", l);
        uris |= !strcmp(l, "text/uri-list");
        txt |= !strncmp(l, "text/plain", 10) || !strcmp(l, "UTF8_STRING") || !strcmp(l, "TEXT");
    }
    if (*img) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        char tmp[512];
        snprintf(tmp, sizeof tmp, "%s/purrkey-qr-XXXXXX", rt ? rt : "/tmp");
        int f = mkstemp(tmp);
        if (f < 0)
            return say_note("can't make a temp file: %s", strerror(errno));
        char *get[] = {"wl-paste", "--no-newline", "--type", img, NULL};
        long r = run(get, f, NULL, 0);
        close(f);
        if (r >= 0)
            from_image(m, tmp);
        else
            say_note("could not read the image from the clipboard");
        unlink(tmp);
        return;
    }
    if (uris) {
        char *get[] = {"wl-paste", "--no-newline", "--type", "text/uri-list", NULL};
        if (run(get, -1, text, sizeof text) <= 0)
            return say_note("could not read the copied files");
        for (char *u = strtok(text, "\r\n"); u; u = strtok(NULL, "\r\n"))
            if (!strncmp(u, "file://", 7))
                from_path(m, u);
        return;
    }
    if (!txt)
        return say_note("the clipboard has nothing usable");
    char *get[] = {"wl-paste", "--no-newline", "--type", "text", NULL};
    n = run(get, -1, text, sizeof text);
    if (n <= 0)
        return say_note("the clipboard is empty");
    if (strstr(text, "otpauth"))
        imp_text(m, text, n);
    else if (n < 1024 && !strchr(text, '\n'))
        from_path(m, text);
    else
        say_note("no otpauth link or file path on the clipboard");
    OPENSSL_cleanse(text, sizeof text);
}

static int edit_line(const char *prompt, char *buf, size_t max, bool hidden) {
    static char clip[1024];
    size_t len = 0;
    buf[0] = 0;
    printf("  %s", prompt);
    fflush(stdout);
    for (;;) {
        int ch, k = key(-1, &ch);
        const char *s = NULL;
        size_t sn = 0;
        if (k == K_QUIT || k == K_ESC)
            return putchar('\n'), -1;
        if (k == K_ENTER)
            return putchar('\n'), len;
        if (k == K_BS && len) {
            buf[--len] = 0;
            if (!hidden)
                fputs("\b \b", stdout);
        }
        char one = ch;
        if (k == K_CHAR)
            s = &one, sn = 1;
        if (k == K_PASTE)
            s = paste, sn = paste_n;
        if (k == K_CTRLV) {
            char *get[] = {"wl-paste", "--no-newline", "--type", "text", NULL};
            long r = run(get, -1, clip, sizeof clip);
            s = clip, sn = r > 0 ? r : 0;
        }
        for (size_t i = 0; i < sn && len < max - 1; i++)
            if (s[i] >= 32 && s[i] < 127) {
                buf[len++] = s[i];
                if (!hidden)
                    putchar(s[i]);
            }
        buf[len] = 0;
        if (k == K_PASTE)
            OPENSSL_cleanse(paste, sizeof paste);
        if (k == K_CTRLV)
            OPENSSL_cleanse(clip, sizeof clip);
        fflush(stdout);
    }
}

static bool manual(imp_t *m) {
    char issuer[64], name[96], sec[160], a[16];
    uint8_t raw[128];
    long sn;
    bool ok = false;
    putchar('\n');
    if (edit_line("issuer: ", issuer, sizeof issuer, false) < 0 || edit_line("account: ", name, sizeof name, false) < 0)
        return false;
    for (;;) {
        if (edit_line("secret (hidden): ", sec, sizeof sec, true) < 0)
            goto out;
        sn = b32dec(sec, strlen(sec), raw, sizeof raw);
        if (sn > 0)
            break;
        say_note("that is not a base32 secret, try again");
    }
    int algo = TA_SHA1, digits = 6, period = 30;
    if (edit_line("change algorithm/digits/period? [y/N] ", a, sizeof a, false) < 0)
        goto out;
    if (a[0] == 'y' || a[0] == 'Y') {
        for (;;) {
            if (edit_line("algorithm [sha1]: ", a, sizeof a, false) < 0)
                goto out;
            algo = !*a || !strcasecmp(a, "sha1") ? TA_SHA1 : !strcasecmp(a, "sha256") ? TA_SHA256 : !strcasecmp(a, "sha512") ? TA_SHA512 : 0;
            if (algo)
                break;
            say_note("sha1, sha256 or sha512");
        }
        for (;;) {
            if (edit_line("digits [6]: ", a, sizeof a, false) < 0)
                goto out;
            digits = *a ? atoi(a) : 6;
            if (digits >= 6 && digits <= 8)
                break;
            say_note("6, 7 or 8");
        }
        for (;;) {
            if (edit_line("period [30]: ", a, sizeof a, false) < 0)
                goto out;
            period = *a ? atoi(a) : 30;
            if (period >= 1 && period <= 255)
                break;
            say_note("1 to 255 seconds");
        }
    }
    imp_put(m, algo, digits, period, raw, sn, issuer, strlen(issuer), name, strlen(name));
    ok = true;
out:
    OPENSSL_cleanse(sec, sizeof sec);
    OPENSSL_cleanse(raw, sizeof raw);
    return ok;
}

static uint32_t host_code(const totp_rec_t *r, time_t now, int *left) {
    int per = r->period ? r->period : 30;
    uint64_t c = now / per;
    *left = per - now % per;
    uint8_t msg[8], d[64];
    for (int i = 7; i >= 0; i--, c >>= 8)
        msg[i] = c;
    unsigned dn = 0;
    const EVP_MD *md = r->algo == TA_SHA256 ? EVP_sha256() : r->algo == TA_SHA512 ? EVP_sha512() : EVP_sha1();
    HMAC(md, r->secret, r->secret_len, msg, 8, d, &dn);
    int o = d[dn - 1] & 15;
    uint32_t v = (uint32_t)(d[o] & 0x7f) << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3], mod = 1;
    OPENSSL_cleanse(d, sizeof d);
    for (int i = 0; i < r->digits; i++)
        mod *= 10;
    return v % mod;
}

static int confirm(imp_t *m) {
    static const char *alg[] = {"", "sha1", "sha256", "sha512"};
    imp_notes(m);
    printf("\r\033[K\n  found %d account%s, check the codes against your other authenticator\n\n", m->n, m->n > 1 ? "s" : "");
    fputs("\033[?25l", stdout);
    for (bool first = true;; first = false) {
        if (!first)
            printf("\r\033[%dA", m->n);
        time_t now = time(NULL);
        for (int i = 0; i < m->n; i++) {
            const totp_rec_t *r = &m->r[i];
            char label[TOTP_ISSUER + TOTP_NAME + 3], code[12];
            snprintf(label, sizeof label, "%.*s%s%.*s", r->issuer_len, r->issuer, r->issuer_len && r->name_len ? ": " : "",
                     r->name_len, r->name);
            int left, half = r->digits / 2;
            uint32_t v = host_code(r, now, &left);
            for (int k = r->digits; k >= 0; k--)
                if (k == half)
                    code[k] = ' ';
                else
                    code[k] = '0' + v % 10, v /= 10;
            code[r->digits + 1] = 0;
            printf("\r\033[K  %-34.34s  %-6s %d digits %3ds   %s  %2ds\n", label, alg[r->algo], r->digits, r->period, code, left);
            OPENSSL_cleanse(code, sizeof code);
        }
        printf("\r\033[K  enter adds %s to the board, esc goes back", m->n > 1 ? "them" : "it");
        fflush(stdout);
        int ch, k = key(250, &ch);
        if (k == K_ENTER || k == K_ESC || k == K_QUIT) {
            fputs("\033[?25h\n", stdout);
            return k == K_ENTER ? 1 : k == K_ESC ? 0 : -1;
        }
    }
}

static void wizard_help(void) {
    fputs("\r\n  add totp accounts\n"
          "    ctrl+v   paste a qr screenshot, a copied qr image file or an otpauth link\n"
          "    enter    type the details by hand\n"
          "    path     type or drop a qr image or otpauth file, then enter\n"
          "    esc      quit\n\n",
          stdout);
}

static int to_wizard(void) {
    if (!isatty(0) || !isatty(1))
        return fprintf(stderr, "purrkey: totp import needs a FILE when not run in a terminal\n"), 2;
    imp_t *m = calloc(1, sizeof *m);
    if (!m || !tty_raw())
        return free(m), fprintf(stderr, "purrkey: no terminal\n"), 1;
    char line[1024];
    size_t len = 0;
    int rc = 1, go = 0;
    wizard_help();
    for (;;) {
        line[len] = 0;
        printf("\r\033[K  > %s", line);
        fflush(stdout);
        int ch, k = key(-1, &ch);
        memset(m, 0, sizeof *m);
        go = 0;
        if (k == K_QUIT || k == K_ESC) {
            putchar('\n');
            break;
        } else if (k == K_CHAR && len < sizeof line - 1) {
            line[len++] = ch;
        } else if (k == K_BS && len) {
            len--;
        } else if (k == K_CTRLV) {
            putchar('\n');
            from_clipboard(m), go = 1;
        } else if (k == K_PASTE) {
            bool blank = true;
            for (size_t i = 0; i < paste_n; i++)
                blank &= paste[i] <= ' ';
            if (blank)
                putchar('\n'), from_clipboard(m), go = 1;
            else if (strstr(paste, "otpauth"))
                putchar('\n'), imp_text(m, paste, paste_n), go = 1;
            else
                for (size_t i = 0; i < paste_n && len < sizeof line - 1; i++)
                    if (paste[i] >= 32 && paste[i] < 127)
                        line[len++] = paste[i];
            OPENSSL_cleanse(paste, sizeof paste);
        } else if (k == K_ENTER) {
            line[len] = 0;
            if (!len) {
                if (!manual(m)) {
                    wizard_help();
                    continue;
                }
            } else {
                putchar('\n');
                from_path(m, line);
            }
            len = 0, go = 1;
        }
        if (!go)
            continue;
        if (!m->n) {
            imp_notes(m);
            say_note("nothing to add, try again");
            continue;
        }
        int c = confirm(m);
        if (c < 0)
            break;
        if (c == 0) {
            wizard_help();
            continue;
        }
        tty_restore();
        rc = imp_send(m);
        break;
    }
    tty_restore();
    OPENSSL_cleanse(m, sizeof *m);
    OPENSSL_cleanse(line, sizeof line);
    free(m);
    return rc;
}

int totp_cmd(int argc, char **argv) {
    static to_t k[TOTP_SLOTS];
    char *end;
    long idx = argc == 3 ? strtol(argv[2], &end, 10) : -1;
    bool num = argc == 3 && !*end && idx >= 0 && idx < TOTP_SLOTS;
    if (argc == 3 && !strcmp(argv[1], "code"))
        return num ? to_code(idx) : usage();
    if (argc == 3 && !strcmp(argv[1], "delete"))
        return num ? to_delete(idx) : usage();
    if (argc == 3 && !strcmp(argv[1], "import"))
        return to_import(argv[2]);
    if (argc == 2 && !strcmp(argv[1], "import"))
        return to_wizard();
    if (argc == 2 && !strcmp(argv[1], "pick")) {
        execlp("purrkey-totp-pick", "purrkey-totp-pick", (char *)NULL);
        return fprintf(stderr, "purrkey: purrkey-totp-pick: %s\n", strerror(errno)), 1;
    }
    bool tsv = argc == 2 && !strcmp(argv[1], "-t");
    if (argc > 1 && !tsv)
        return usage();
    int n = to_fetch(k, TOTP_SLOTS);
    if (n < 0)
        return 1;
    int w = 6;
    for (int i = 0; i < n; i++) {
        int l = strlen(k[i].issuer);
        w = l > w ? l : w;
    }
    for (int i = 0; i < n; i++) {
        if (tsv)
            printf("%u\t%s\t%s\n", k[i].it.idx, k[i].issuer, k[i].name);
        else
            printf("%3u  %-*s  %s\n", k[i].it.idx, w, k[i].issuer, k[i].name);
    }
    if (!n && !tsv)
        fputs("no totp accounts on the board\n", stderr);
    return 0;
}
