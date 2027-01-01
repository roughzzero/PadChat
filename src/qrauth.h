/* Discord "Scan QR Code" login (remote auth v2). The private key is made on the
 * console and the token is only ever saved to TOKEN_FILE. */
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

void plog(const char *fmt, ...);

static pthread_mutex_t g_qr_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_qr_url[128], g_qr_status[160] = "Getting a QR code from Discord...";

static atomic_int g_qr_dead; /* no more codes until Cross is pressed */

static void qr_show(const char *url, const char *status) {
    pthread_mutex_lock(&g_qr_lock);
    if (url) snprintf(g_qr_url, sizeof g_qr_url, "%s", url);
    snprintf(g_qr_status, sizeof g_qr_status, "%s", status);
    pthread_mutex_unlock(&g_qr_lock);
    atomic_store(&g_dirty, 1);
}

/* Logs one OpenSSL step. Only the step name, return value and error text. */
static int qr_step(const char *name, int rc) {
    char why[160] = "no OpenSSL error";
    unsigned long e = ERR_get_error();
    if (e) ERR_error_string_n(e, why, sizeof why);
    plog("qr: %s returned %d (%s)", name, rc, why);
    ERR_clear_error();
    return rc;
}

/* One RSA private key operation. 1 = ok. *n is the size of out, then the result. */
static int qr_rsa(EVP_PKEY *key, int padding, const unsigned char *in, size_t in_len,
                  unsigned char *out, size_t *n) {
    ERR_clear_error();
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(key, NULL);
    int ok = qr_step("ctx_new", c != NULL) > 0
        && qr_step("decrypt_init", EVP_PKEY_decrypt_init(c)) > 0
        && qr_step("set_padding", EVP_PKEY_CTX_set_rsa_padding(c, padding)) > 0;
    if (ok && padding == RSA_PKCS1_OAEP_PADDING)
        ok = qr_step("set_oaep_md", EVP_PKEY_CTX_set_rsa_oaep_md(c, EVP_sha256())) > 0
            && qr_step("set_mgf1_md", EVP_PKEY_CTX_set_rsa_mgf1_md(c, EVP_sha256())) > 0;
    if (ok) ok = qr_step("decrypt", EVP_PKEY_decrypt(c, out, n, in, in_len)) > 0;
    EVP_PKEY_CTX_free(c);
    return ok;
}

/* RSA-OAEP with SHA-256. Returns the plain length, or -1. */
static int qr_decrypt(EVP_PKEY *key, const char *b64, unsigned char *out, size_t cap) {
    unsigned char in[1024], plain[512], raw[512];
    size_t len = strlen(b64), n = sizeof plain;
    if (!len || len % 4 || len / 4 * 3 > sizeof in) {
        plog("qr: bad ciphertext text, %d chars", (int)len);
        return -1;
    }
    int in_len = EVP_DecodeBlock(in, (const unsigned char *)b64, (int)len);
    if (in_len < 0) { plog("qr: base64 decode failed"); return -1; }
    in_len -= (b64[len - 1] == '=') + (b64[len - 2] == '=');
    plog("qr: ciphertext %d chars, %d bytes", (int)len, in_len);

    int result = -1;
    if (qr_rsa(key, RSA_PKCS1_OAEP_PADDING, in, (size_t)in_len, plain, &n)) {
        result = (int)n;
    } else {
        /* Fallback: raw RSA, then remove the OAEP padding ourselves. */
        size_t k = sizeof raw;
        if (qr_rsa(key, RSA_NO_PADDING, in, (size_t)in_len, raw, &k))
            result = qr_step("oaep_check", RSA_padding_check_PKCS1_OAEP_mgf1(
                plain, sizeof plain, raw, (int)k, (int)k, NULL, 0,
                EVP_sha256(), EVP_sha256()));
    }

    if (result >= 0 && (size_t)result <= cap) {
        memcpy(out, plain, (size_t)result);
    } else {
        if (result >= 0) plog("qr: result too big, %d bytes", result);
        result = -1;
    }
    OPENSSL_cleanse(plain, sizeof plain);
    OPENSSL_cleanse(raw, sizeof raw);
    return result;
}

static int qr_send(CURL *c, const char *s) {
    size_t sent = 0;
    return curl_ws_send(c, s, strlen(s), &sent, 0, CURLWS_TEXT) == CURLE_OK && sent == strlen(s);
}

/* Shows the challenge and waits for the person to solve it on their phone.
 * On success adds the answer to the request headers. */
static int qr_captcha(const J *j, struct curl_slist **h) {
    static char answer[8192], line[8300];
    const char *service = j_s(j, "captcha_service");
    plog("qr: CAPTCHA wanted (%.16s, rqdata %d chars)", service, (int)strlen(j_s(j, "captcha_rqdata")));
    if (strcmp(service, "hcaptcha") || !captcha_begin(j_s(j, "captcha_sitekey"), j_s(j, "captcha_rqdata")))
        return 0;
    char url[128];
    snprintf(url, sizeof url, "%scaptcha", g_login_url);
    qr_show(url, "Discord wants a CAPTCHA. Scan this with your phone's camera (same Wi-Fi).");
    Uint32 start = SDL_GetTicks();
    while (!captcha_take(answer, sizeof answer)) {
        if (atomic_load(&g_quit) || atomic_load(&g_got_token) || SDL_GetTicks() - start >= 150000) {
            captcha_end();
            return 0;
        }
        SDL_Delay(100);
    }
    qr_show("", "Logging in...");
    snprintf(line, sizeof line, "X-Captcha-Key: %s", answer);
    *h = curl_slist_append(*h, line);
    const char *names[][2] = {{"captcha_rqtoken", "X-Captcha-Rqtoken"},
                              {"captcha_session_id", "X-Captcha-Session-Id"}};
    for (int i = 0; i < 2; i++) {
        const char *v = j_s(j, names[i][0]);
        if (*v && !strpbrk(v, "\r\n")) {
            snprintf(line, sizeof line, "%s: %s", names[i][1], v);
            *h = curl_slist_append(*h, line);
        }
    }
    return 1;
}

/* Swaps the ticket for the token. 1 = logged in, -1 = don't retry. */
static int qr_finish(EVP_PKEY *key, const char *ticket) {
    char body[2048];
    if (!*ticket || strpbrk(ticket, "\"\\") || strlen(ticket) > 1900) return 0;
    snprintf(body, sizeof body, "{\"ticket\":\"%s\"}", ticket);
    struct curl_slist *h = curl_slist_append(NULL, "Content-Type: application/json");
    int result = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        struct Buf b = {0};
        long st = http(API_BASE "/users/@me/remote-auth/login", h, body, &b);
        curl_slist_free_all(h);
        h = NULL;
        J *j = j_parse(b.data);
        free(b.data);
        unsigned char token[sizeof g_token];
        int n = st == 200 ? qr_decrypt(key, j_s(j, "encrypted_token"), token, sizeof token - 1) : -1;
        int again = 0;
        plog("qr: login returned HTTP %ld", st);
        if (n > 0 && !atomic_load(&g_got_token)) {
            token[n] = 0;
            snprintf(g_token, sizeof g_token, "%s", (char *)token);
            FILE *f = fopen(TOKEN_FILE, "w");
            if (f) { fputs(g_token, f); fclose(f); }
            atomic_store(&g_got_token, 1);
            result = 1;
        } else if (j_get(j, "captcha_key")) {
            h = curl_slist_append(NULL, "Content-Type: application/json");
            again = attempt < 2 && qr_captcha(j, &h);
            if (!again) {
                qr_show("", "CAPTCHA not completed. Use the token page instead.");
                result = -1;
            }
        }
        j_free(j);
        if (!again) break;
    }
    curl_slist_free_all(h);
    return result;
}

/* One QR code, from connect to expiry. Returns -1 to stop trying. */
static int qr_session(EVP_PKEY *key) {
    CURL *c = curl_easy_init();
    if (!c) { plog("qr: curl_easy_init failed"); return 0; }
    console_curl_setup(c);
    struct curl_slist *h = curl_slist_append(NULL, "Origin: https://discord.com");
    curl_easy_setopt(c, CURLOPT_URL, "wss://remote-auth-gateway.discord.gg/?v=2");
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PadChat/0.2 (PS5 homebrew; +unofficial)");
    if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(c, CURLOPT_CAINFO, CA_FILE);

    Uint32 asked = SDL_GetTicks();
    CURLcode con = curl_easy_perform(c);
    long http_status = 0, os_err = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http_status);
    curl_easy_getinfo(c, CURLINFO_OS_ERRNO, &os_err);
    plog("qr: connect %d (%s), HTTP %ld, errno %ld, after %u ms", (int)con, curl_easy_strerror(con), http_status, os_err,
         (unsigned)(SDL_GetTicks() - asked));
    int result = 0, connected = con == CURLE_OK;
    char msg[8192], out[1024];
    size_t len = 0;
    Uint32 start = SDL_GetTicks(), beat = start, every = 30000, heard = start;
    int have_code = 0;
    while (connected && !atomic_load(&g_quit) && !atomic_load(&g_got_token)
           && SDL_GetTicks() - start < 180000) {
        /* A connection that goes quiet before the code arrives is replaced at once,
         * instead of sitting here until the three minutes are up. */
        if (!have_code && SDL_GetTicks() - heard >= 8000) { plog("qr: no answer for 8 s, reconnecting"); break; }
        if (SDL_GetTicks() - beat >= every) {
            if (!qr_send(c, "{\"op\":\"heartbeat\"}")) { plog("qr: heartbeat send failed"); break; }
            beat = SDL_GetTicks();
        }
        size_t got = 0;
        const struct curl_ws_frame *meta = NULL;
        CURLcode rc = curl_ws_recv(c, msg + len, sizeof msg - 1 - len, &got, &meta);
        if (rc == CURLE_AGAIN) { SDL_Delay(50); continue; }
        if (rc != CURLE_OK || !meta) { plog("qr: receive failed %d (%s)", (int)rc, curl_easy_strerror(rc)); break; }
        if (meta->flags & CURLWS_CLOSE) {
            int code = got >= 2 ? ((unsigned char)msg[len] << 8) | (unsigned char)msg[len + 1] : 0;
            plog("qr: server closed the connection, code %d", code);
            break;
        }
        if (!(meta->flags & (CURLWS_TEXT | CURLWS_CONT))) continue;
        len += got;
        heard = SDL_GetTicks();
        if (meta->bytesleft || (meta->flags & CURLWS_CONT)) {
            if (len >= sizeof msg - 1) break;
            continue;
        }
        msg[len] = 0;
        len = 0;
        J *j = j_parse(msg);
        const char *op = j_s(j, "op");
        int done = 0;
        plog("qr: received %.32s", op);
        if (!strcmp(op, "hello")) {
            int ms = atoi(j_s(j, "heartbeat_interval"));
            if (ms >= 1000) every = (Uint32)ms;
            unsigned char *der = NULL, b64[800];
            int n = i2d_PUBKEY(key, &der);
            if (n > 0 && n < 500) {
                EVP_EncodeBlock(b64, der, n);
                snprintf(out, sizeof out, "{\"op\":\"init\",\"encoded_public_key\":\"%s\"}", b64);
                done = !qr_send(c, out);
            } else done = 1;
            OPENSSL_free(der);
        } else if (!strcmp(op, "nonce_proof")) {
            unsigned char nonce[256], b64[360];
            const char *enc = j_s(j, "encrypted_nonce");
            int n = qr_decrypt(key, enc, nonce, sizeof nonce);
            plog("qr: challenge %d chars, decrypted %d bytes", (int)strlen(enc), n);
            if (n > 0) {
                EVP_EncodeBlock(b64, nonce, n);
                for (unsigned char *p = b64; *p; p++) {
                    if (*p == '+') *p = '-';
                    else if (*p == '/') *p = '_';
                    else if (*p == '=') { *p = 0; break; }
                }
                snprintf(out, sizeof out, "{\"op\":\"nonce_proof\",\"nonce\":\"%s\"}", b64);
                done = !qr_send(c, out);
                plog("qr: answer %s", done ? "send failed" : "sent");
            } else done = 1;
        } else if (!strcmp(op, "pending_remote_init")) {
            char url[128];
            snprintf(url, sizeof url, "https://discord.com/ra/%s", j_s(j, "fingerprint"));
            qr_show(url, "Waiting for you to scan...");
            have_code = 1;
            plog("qr: code on screen %u ms after connecting", (unsigned)(SDL_GetTicks() - asked));
        } else if (!strcmp(op, "pending_ticket")) {
            unsigned char user[256];
            int n = qr_decrypt(key, j_s(j, "encrypted_user_payload"), user, sizeof user - 1);
            char line[160] = "Scanned. Approve the login on your phone.";
            if (n > 0) { /* id:discriminator:avatar:username */
                user[n] = 0;
                char *name = strrchr((char *)user, ':');
                if (name) snprintf(line, sizeof line, "Approve on your phone to log in as %.64s", name + 1);
            }
            qr_show(NULL, line);
        } else if (!strcmp(op, "pending_login")) {
            qr_show(NULL, "Logging in...");
            result = qr_finish(key, j_s(j, "ticket"));
            done = 1;
        } else if (!strcmp(op, "cancel")) done = 1;
        if (done) plog("qr: session ends at %.32s", op);
        j_free(j);
        if (done) break;
    }
    curl_slist_free_all(h);
    curl_easy_cleanup(c);
    return result;
}

static void *qr_thread(void *arg) {
    (void)arg;
    int failed = 0;
    while (!atomic_load(&g_quit) && !atomic_load(&g_got_token)) {
        EVP_PKEY *key = EVP_PKEY_Q_keygen(NULL, NULL, "RSA", (size_t)2048);
        if (!key) plog("qr: RSA key generation failed");
        int r = key ? qr_session(key) : -1;
        EVP_PKEY_free(key);
        if (atomic_load(&g_got_token)) break;
        if (r < 0) { if (!key) qr_show("", "QR login failed. Use the token page."); break; }
        pthread_mutex_lock(&g_qr_lock);
        failed = g_qr_url[0] ? 0 : failed + 1; /* no code at all counts as a failure */
        pthread_mutex_unlock(&g_qr_lock);
        if (failed >= 12) { qr_show("", "Can't get a Discord QR code. Use the token page."); break; }
        qr_show("", failed >= 2 ? "Slow connection, still trying to get a QR code..." : "Getting a new QR code...");
        SDL_Delay(failed < 5 ? 500 : 3000);
    }
    if (!atomic_load(&g_quit) && !atomic_load(&g_got_token)) {
        char why[160], line[200];
        pthread_mutex_lock(&g_qr_lock);
        snprintf(why, sizeof why, "%s", g_qr_status);
        pthread_mutex_unlock(&g_qr_lock);
        snprintf(line, sizeof line, "%s Cross: new code.", why);
        qr_show("", line);
        atomic_store(&g_qr_dead, 1);
    }
    return NULL;
}
static void qr_start(void) {
    pthread_t t;
    if (!pthread_create(&t, NULL, qr_thread, NULL)) pthread_detach(t);
    else atomic_store(&g_qr_dead, 1);
}
