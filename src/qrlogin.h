/*
 * "Log in with QR code", as on discord.com: the Discord phone app scans the code,
 * you approve it there, and Discord sends the token to this console only,
 * encrypted with a key made here for that one attempt.
 * Protocol: https://docs.discord.food/remote-authentication/desktop
 *
 * Include after json.h, http() and save_token().
 */
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#ifndef QR_GATEWAY
#define QR_GATEWAY "wss://remote-auth-gateway.discord.gg/?v=2"
#endif
#ifndef QR_EXCHANGE
#define QR_EXCHANGE API_BASE "/users/@me/remote-auth/login"
#endif

enum { QR_CONNECTING, QR_READY, QR_SCANNED, QR_SIGNING, QR_FAILED };
/* what the login screen shows; written by the worker, read under g_qr_lock */
typedef struct { int state; char url[128], id[24], avatar[48], name[64], note[160]; } QrView;
static QrView g_qr;
static pthread_mutex_t g_qr_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_qr_retry = 0, g_qr_quit = 0;

static void qr_publish(const QrView *v) {
    pthread_mutex_lock(&g_qr_lock); g_qr = *v; pthread_mutex_unlock(&g_qr_lock);
    atomic_store(&g_dirty, 1);
}
static QrView qr_view(void) {
    pthread_mutex_lock(&g_qr_lock); QrView v = g_qr; pthread_mutex_unlock(&g_qr_lock);
    return v;
}
static void qr_state(int state, const char *note) {
    QrView v = {0};
    v.state = state; snprintf(v.note, sizeof v.note, "%s", note);
    qr_publish(&v);
}

/* ------------------------------- crypto ---------------------------------- */
static EVP_PKEY *qr_keygen(void) {
    EVP_PKEY *key = NULL;
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
    if (c && EVP_PKEY_keygen_init(c) > 0 && EVP_PKEY_CTX_set_rsa_keygen_bits(c, 2048) > 0)
        if (EVP_PKEY_keygen(c, &key) <= 0) key = NULL;
    EVP_PKEY_CTX_free(c);
    return key;
}
/* base64url without padding; out needs 4 * ((n + 2) / 3) + 1 bytes */
static void qr_b64url(const unsigned char *in, int n, char *out) {
    int len = EVP_EncodeBlock((unsigned char *)out, in, n);
    while (len && out[len - 1] == '=') out[--len] = 0;
    for (char *p = out; *p; p++) { if (*p == '+') *p = '-'; else if (*p == '/') *p = '_'; }
}
/* Decodes base64 and decrypts it (RSA-OAEP, SHA-256). Returns the length, or -1. */
static int qr_decrypt(EVP_PKEY *key, const char *b64, unsigned char *out, size_t cap) {
    unsigned char raw[516];
    size_t len = strlen(b64);
    if (!len || len % 4 || len / 4 * 3 > sizeof raw) return -1;
    int n = EVP_DecodeBlock(raw, (const unsigned char *)b64, (int)len);
    if (n < 0) return -1;
    n -= (b64[len - 1] == '=') + (b64[len - 2] == '=');
    int result = -1;
    unsigned char plain[256]; size_t plain_len = sizeof plain;
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(key, NULL);
    if (c && EVP_PKEY_decrypt_init(c) > 0 &&
        EVP_PKEY_CTX_set_rsa_padding(c, RSA_PKCS1_OAEP_PADDING) > 0 &&
        EVP_PKEY_CTX_set_rsa_oaep_md(c, EVP_sha256()) > 0 &&
        EVP_PKEY_CTX_set_rsa_mgf1_md(c, EVP_sha256()) > 0 &&
        EVP_PKEY_decrypt(c, plain, &plain_len, raw, (size_t)n) > 0 && plain_len < cap) {
        memcpy(out, plain, plain_len); out[plain_len] = 0; result = (int)plain_len;
    }
    EVP_PKEY_CTX_free(c);
    return result;
}

/* ------------------------------ websocket -------------------------------- */
static int qr_send(CURL *c, const char *msg) {
    size_t len = strlen(msg), done = 0;
    for (int tries = 0; done < len && tries < 100; tries++) {
        size_t sent = 0;
        CURLcode rc = curl_ws_send(c, msg + done, len - done, &sent, 0, CURLWS_TEXT);
        done += sent;
        if (rc == CURLE_AGAIN) SDL_Delay(20);
        else if (rc != CURLE_OK) return 0;
    }
    return done == len;
}

/* Trades the ticket for the token. Returns 1 when logged in. */
static int qr_finish(EVP_PKEY *key, const char *ticket) {
    char body[1024];
    /* the ticket goes into JSON as it is, so refuse anything that would break out */
    if (!ticket[0] || strpbrk(ticket, "\"\\") || strlen(ticket) > sizeof body - 20) return 0;
    snprintf(body, sizeof body, "{\"ticket\":\"%s\"}", ticket);
    struct curl_slist *h = curl_slist_append(NULL, "Content-Type: application/json");
    struct Buf b = {0};
    long st = http(QR_EXCHANGE, h, body, &b);
    curl_slist_free_all(h);
    J *j = j_parse(b.data);
    unsigned char token[256];
    int ok = st == 200 && qr_decrypt(key, j_s(j, "encrypted_token"), token, sizeof token) > 0;
    if (ok) save_token((char *)token);
    else if (j_get(j, "captcha_key"))
        qr_state(QR_FAILED, "Discord asked for a captcha, which PadChat can't show.");
    else {
        char note[160];
        snprintf(note, sizeof note, "Discord didn't finish the login (error %ld).", st);
        qr_state(QR_FAILED, note);
    }
    j_free(j); free(b.data);
    return ok;
}

enum { QR_END_LOST, QR_END_AGAIN, QR_END_DONE, QR_END_STOP };

/* One code: connect, show it, wait for the phone. */
static int qr_session(void) {
    int end = QR_END_LOST;
    CURL *c = curl_easy_init();
    EVP_PKEY *key = qr_keygen();
    unsigned char *der = NULL;
    int der_len = key ? i2d_PUBKEY(key, &der) : 0;
    struct curl_slist *h = curl_slist_append(NULL, "Origin: https://discord.com");
    if (!c || der_len <= 0 || der_len > 400) goto out;

    curl_easy_setopt(c, CURLOPT_URL, QR_GATEWAY);
    curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 2L); /* websocket */
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PadChat/0.2 (PS5 homebrew; +unofficial)");
    if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(c, CURLOPT_CAINFO, CA_FILE);
    if (curl_easy_perform(c) != CURLE_OK) goto out;

    static char msg[4096];
    size_t have = 0;
    Uint32 beat_ms = 0, next_beat = 0, heard = SDL_GetTicks();
    int acked = 1;
    while (!atomic_load(&g_qr_quit) && !atomic_load(&g_got_token)) {
        if (beat_ms && SDL_TICKS_PASSED(SDL_GetTicks(), next_beat)) {
            if (!acked || !qr_send(c, "{\"op\":\"heartbeat\"}")) goto out; /* dead connection */
            acked = 0; next_beat = SDL_GetTicks() + beat_ms;
        }
        if (!beat_ms && SDL_TICKS_PASSED(SDL_GetTicks(), heard + 15000)) goto out; /* no hello */

        size_t n = 0;
        const struct curl_ws_frame *f = NULL;
        CURLcode rc = curl_ws_recv(c, msg + have, sizeof msg - 1 - have, &n, &f);
        if (rc == CURLE_AGAIN) { SDL_Delay(50); continue; }
        if (rc != CURLE_OK || !f || (f->flags & CURLWS_CLOSE)) goto out;
        if (!(f->flags & CURLWS_TEXT)) continue;
        have += n;
        if (f->bytesleft || (f->flags & CURLWS_CONT)) {
            if (have >= sizeof msg - 1) goto out;
            continue;
        }
        msg[have] = 0; have = 0;

        J *j = j_parse(msg);
        const char *op = j_s(j, "op");
        int fail = 0;
        if (!strcmp(op, "hello")) {
            int ms = atoi(j_s(j, "heartbeat_interval"));
            beat_ms = ms >= 1000 ? (Uint32)ms : 40000;
            next_beat = SDL_GetTicks() + beat_ms;
            char pub[600], out[700];
            EVP_EncodeBlock((unsigned char *)pub, der, der_len);
            snprintf(out, sizeof out, "{\"op\":\"init\",\"encoded_public_key\":\"%s\"}", pub);
            fail = !qr_send(c, out);
        } else if (!strcmp(op, "heartbeat_ack")) acked = 1;
        else if (!strcmp(op, "nonce_proof")) {
            unsigned char nonce[256];
            int len = qr_decrypt(key, j_s(j, "encrypted_nonce"), nonce, sizeof nonce);
            char proof[360], out[420];
            if (len > 0) {
                qr_b64url(nonce, len, proof);
                snprintf(out, sizeof out, "{\"op\":\"nonce_proof\",\"nonce\":\"%s\"}", proof);
            }
            fail = len <= 0 || !qr_send(c, out);
        } else if (!strcmp(op, "pending_remote_init")) {
            /* the code must stand for our own key, or a scan would log in someone else */
            unsigned char sum[SHA256_DIGEST_LENGTH]; char mine[48];
            SHA256(der, (size_t)der_len, sum);
            qr_b64url(sum, sizeof sum, mine);
            if (strcmp(mine, j_s(j, "fingerprint"))) fail = 1;
            else {
                QrView v = {0};
                v.state = QR_READY;
                snprintf(v.url, sizeof v.url, "https://discord.com/ra/%s", mine);
                qr_publish(&v);
            }
        } else if (!strcmp(op, "pending_ticket")) {
            /* "id:discriminator:avatar:username" of whoever scanned */
            unsigned char who[256];
            if (qr_decrypt(key, j_s(j, "encrypted_user_payload"), who, sizeof who) > 0) {
                QrView v = {0};
                v.state = QR_SCANNED;
                char *p = (char *)who, *part[4] = {"", "", "", ""};
                for (int i = 0; i < 4 && p; i++) {
                    part[i] = p;
                    p = i < 3 ? strchr(p, ':') : NULL;
                    if (p) *p++ = 0;
                }
                snprintf(v.id, sizeof v.id, "%s", part[0]);
                snprintf(v.avatar, sizeof v.avatar, "%s", strcmp(part[2], "0") ? part[2] : "");
                snprintf(v.name, sizeof v.name, "%s", part[3]);
                qr_publish(&v);
            }
        } else if (!strcmp(op, "pending_login")) {
            qr_state(QR_SIGNING, "");
            end = qr_finish(key, j_s(j, "ticket")) ? QR_END_DONE : QR_END_STOP;
            j_free(j);
            goto out;
        } else if (!strcmp(op, "cancel")) {
            end = QR_END_AGAIN;
            j_free(j);
            goto out;
        }
        j_free(j);
        if (fail) goto out;
    }
out:
    curl_slist_free_all(h);
    if (c) curl_easy_cleanup(c);
    OPENSSL_free(der);
    EVP_PKEY_free(key);
    return end;
}

static void *qr_thread(void *arg) {
    (void)arg;
    int lost = 0; /* failures in a row */
    qr_state(QR_CONNECTING, "");
    while (!atomic_load(&g_qr_quit) && !atomic_load(&g_got_token)) {
        atomic_store(&g_qr_retry, 0);
        int end = qr_session();
        if (end == QR_END_DONE || atomic_load(&g_got_token)) break;
        if (end == QR_END_STOP) { /* wait to be asked */
            while (!atomic_load(&g_qr_retry) && !atomic_load(&g_qr_quit) && !atomic_load(&g_got_token)) SDL_Delay(50);
            qr_state(QR_CONNECTING, "");
            continue;
        }
        /* an expired or cancelled code gets replaced at once; failures back off */
        int had_code = qr_view().state != QR_CONNECTING;
        lost = end == QR_END_AGAIN || had_code ? 0 : lost < 5 ? lost + 1 : 5;
        qr_state(QR_CONNECTING, lost > 1 ? "Can't reach Discord. Still trying..." : "");
        for (int i = 0; i < 20 + lost * 100 && !atomic_load(&g_qr_retry) && !atomic_load(&g_qr_quit); i++) SDL_Delay(50);
    }
    return NULL;
}
