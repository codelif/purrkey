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
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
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
