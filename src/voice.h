/* Voice calls: voice gateway v8, UDP with AES-256-GCM, DAVE end-to-end encryption
 * and Opus. The DAVE handshake and packet rules follow dcord's src/voice.c and
 * voice_proto.c (github.com/abhi245y/dcord).
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One thread per call owns the sockets and all of libdave. A second reads the
 * microphone. SDL's audio callback mixes what the others say. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <dave/dave.h>
#include <openssl/evp.h>
#include <opus/opus.h>

#define V_FRAME 960 /* 20 ms at 48 kHz, mono */
#define V_PEERS 16
#define V_RING (V_FRAME * 12)
#define V_USERS 64

enum { VC_OFF, VC_JOINING, VC_ON, VC_FAILED };
typedef struct {
    uint32_t ssrc; char user[24];
    OpusDecoder *dec; DAVEDecryptorHandle dave;
    uint16_t seq; int seen, playing, head, count;
    int16_t pcm[V_RING];
} VPeer;
static struct {
    CURL *ws; int udp; uint32_t ssrc, counter, ts; uint16_t rtp_seq; uint8_t key[32];
    long long seq_ack; Uint32 hb_every, hb_next; int hb_acked, ready;
    DAVESessionHandle dave; DAVEEncryptorHandle enc;
    int version, pending, grouped, readds;
    uint8_t ext[512]; size_t ext_len;
    char users[V_USERS][24]; int nusers;
    char guild[24], channel[24], session[96], token[128], endpoint[200];
} V;
static VPeer g_peer[V_PEERS];
static pthread_mutex_t g_mix_lock = PTHREAD_MUTEX_INITIALIZER, g_mic_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_vstate, g_vstop, g_vrunning, g_vmuted, g_vdeaf, g_vmic_ok, g_vsecure;
static int16_t g_mic[V_FRAME * 5];
static int g_mic_n;
static char g_vwhy[128];

static void voice_fail(const char *why) {
    COPY(g_vwhy, why);
    plog("voice: %s", why);
    atomic_store(&g_vstate, VC_FAILED);
    atomic_store(&g_vstop, 1);
    atomic_store(&g_dirty, 1);
}

/* ------------------------------- microphone ------------------------------- */
#ifdef __PROSPERO__
int sceKernelLoadStartModule(const char *, size_t, const void *, uint32_t, void *, int *);
const char *sceKernelGetFsSandboxRandomWord(void);
int sceKernelDlsym(int, const char *, void **);
int sceUserServiceGetForegroundUser(int *);
#endif
static void *mic_thread(void *arg) {
    (void)arg;
    int16_t grain[256];
#ifdef __PROSPERO__
    /* Looked up at run time: if this firmware will not give them out, the call is listen-only. */
    int (*in_open)(int, int, int, unsigned, unsigned, unsigned) = NULL;
    int (*in_read)(int, void *) = NULL;
    int (*in_close)(int) = NULL;
    char path[160];
    const char *box_ = sceKernelGetFsSandboxRandomWord();
    snprintf(path, sizeof path, "/%s/common/lib/libSceAudioIn.sprx", box_ ? box_ : "system");
    int lib = sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL), user = -1, handle = -1;
    if (lib >= 0) {
        sceKernelDlsym(lib, "sceAudioInOpen", (void **)&in_open);
        sceKernelDlsym(lib, "sceAudioInInput", (void **)&in_read);
        sceKernelDlsym(lib, "sceAudioInClose", (void **)&in_close);
    }
    sceUserServiceGetForegroundUser(&user);
    if (in_open && in_read && in_close && user >= 0) handle = in_open(user, 0, 0, 256, 48000, 1);
    plog("voice: microphone module %d, port %d", lib, handle);
    if (handle < 0) return NULL;
#else
    unsigned tone = 0; /* the desktop test sends a 440 Hz tone */
#endif
    atomic_store(&g_vmic_ok, 1);
    atomic_store(&g_dirty, 1);
    while (!atomic_load(&g_vstop) && !atomic_load(&g_quit)) {
#ifdef __PROSPERO__
        if (in_read(handle, grain) < 0) break;
#else
        for (int i = 0; i < 256; i++) grain[i] = (int16_t)(6000 * SDL_sinf(tone++ * 6.2831853f * 440 / 48000));
        SDL_Delay(5);
#endif
        pthread_mutex_lock(&g_mic_lock);
        if (g_mic_n + 256 > V_FRAME * 5) g_mic_n = 0; /* the sender fell behind: drop, don't lag */
        memcpy(g_mic + g_mic_n, grain, sizeof grain);
        g_mic_n += 256;
        pthread_mutex_unlock(&g_mic_lock);
    }
#ifdef __PROSPERO__
    in_close(handle);
#endif
    atomic_store(&g_vmic_ok, 0);
    return NULL;
}

/* -------------------------------- playback -------------------------------- */
static void mix_audio(void *arg, Uint8 *stream, int len) {
    (void)arg;
    int16_t *out = (int16_t *)stream;
    int n = len / 2;
    memset(stream, 0, len);
    pthread_mutex_lock(&g_mix_lock);
    for (int p = 0; p < V_PEERS; p++) {
        VPeer *v = &g_peer[p];
        if (!v->playing) continue;
        for (int i = 0; i < n && v->count; i++, v->count--) {
            int s = atomic_load(&g_vdeaf) ? 0 : out[i] + v->pcm[v->head];
            out[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            v->head = (v->head + 1) % V_RING;
        }
        if (!v->count) v->playing = 0; /* build up a little again before resuming */
    }
    pthread_mutex_unlock(&g_mix_lock);
#ifdef VOICE_URL
    static int heard;
    for (int i = 0; i < n && !heard; i++)
        if (out[i] > 3000) { heard = 1; plog("voice test: audio reached the output"); }
#endif
}
static void peer_push(VPeer *v, const int16_t *pcm, int n) {
    pthread_mutex_lock(&g_mix_lock);
    for (int i = 0; i < n; i++) {
        if (v->count == V_RING) { v->head = (v->head + 1) % V_RING; v->count--; }
        v->pcm[(v->head + v->count++) % V_RING] = pcm[i];
    }
    if (v->count >= V_FRAME * 3) v->playing = 1;
    pthread_mutex_unlock(&g_mix_lock);
}

/* ------------------------------- encryption ------------------------------- */
static size_t rtp_header_len(const uint8_t *p, size_t len) {
    if (len < 12 || (p[0] >> 6) != 2) return 0;
    size_t n = 12 + 4 * (size_t)(p[0] & 0x0f);
    if (p[0] & 0x10) n += 4; /* the extension's preamble is clear, its words are not */
    return n <= len ? n : 0;
}
/* AES-256-GCM "rtpsize": header as extra data; then body, 16-byte tag, 4-byte counter (the nonce). */
static int gcm(int seal, const uint8_t *key, const uint8_t *counter, const uint8_t *aad, int naad,
               const uint8_t *in, int n, uint8_t *out, uint8_t *tag) {
    uint8_t nonce[12] = {0};
    memcpy(nonce, counter, 4);
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int len, ok = c && EVP_CipherInit_ex(c, EVP_aes_256_gcm(), NULL, key, nonce, seal) &&
                  EVP_CipherUpdate(c, NULL, &len, aad, naad) && EVP_CipherUpdate(c, out, &len, in, n) &&
                  (seal || EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16, tag)) &&
                  EVP_CipherFinal_ex(c, out + len, &len) &&
                  (!seal || EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, tag));
    EVP_CIPHER_CTX_free(c);
    return ok;
}

static void peer_key(VPeer *p) {
    if (!V.dave || V.version <= 0 || !p->user[0]) return;
    DAVEKeyRatchetHandle r = daveSessionGetKeyRatchet(V.dave, p->user);
    if (r) { daveDecryptorTransitionToKeyRatchet(p->dave, r); daveKeyRatchetDestroy(r); }
}
/* New keys take effect: ours and everyone's. */
static void rekey(void) {
    DAVEKeyRatchetHandle r = V.dave && V.version > 0 && V.grouped ? daveSessionGetKeyRatchet(V.dave, g_me_id) : NULL;
    daveEncryptorSetKeyRatchet(V.enc, r);
    if (r) daveKeyRatchetDestroy(r);
    atomic_store(&g_vsecure, V.version > 0 ? (V.grouped ? 1 : 2) : 0); /* 2: keys not agreed yet */
    for (int i = 0; i < V_PEERS; i++) if (g_peer[i].ssrc) peer_key(&g_peer[i]);
    atomic_store(&g_dirty, 1);
}
static VPeer *peer_for(uint32_t ssrc) {
    for (int i = 0; i < V_PEERS; i++) if (g_peer[i].ssrc == ssrc) return &g_peer[i];
    return NULL;
}
static void peer_free(VPeer *p) {
    pthread_mutex_lock(&g_mix_lock);
    p->playing = p->count = 0;
    pthread_mutex_unlock(&g_mix_lock);
    if (p->dec) opus_decoder_destroy(p->dec);
    if (p->dave) daveDecryptorDestroy(p->dave);
    p->dec = NULL; p->dave = NULL; p->ssrc = 0; p->seen = 0; p->user[0] = 0;
}
static void peer_map(uint32_t ssrc, const char *user) {
    if (!ssrc || !*user) return;
    VPeer *p = peer_for(ssrc);
    if (p && !strcmp(p->user, user)) return;
    if (!p) p = peer_for(0);
    if (!p) return;
    peer_free(p);
    int err;
    p->dec = opus_decoder_create(48000, 1, &err);
    p->dave = daveDecryptorCreate();
    if (!p->dec || !p->dave) { peer_free(p); return; }
    p->ssrc = ssrc; COPY(p->user, user);
    peer_key(p);
}

static void udp_receive(void) {
    uint8_t pkt[2048], plain[2048], opus[2048];
    ssize_t n;
    while ((n = recv(V.udp, pkt, sizeof pkt, MSG_DONTWAIT)) > 0) {
        if (n < 12 + 20 || (pkt[1] & 0x7f) != 0x78) continue;
        size_t body = n - 20, h = rtp_header_len(pkt, body);
        if (!h || !gcm(0, V.key, pkt + n - 4, pkt, (int)h, pkt + h, (int)(body - h), plain, pkt + body)) continue;
        size_t len = body - h, skip = 0;
        if (pkt[0] & 0x10) skip = 4 * (size_t)(pkt[h - 2] << 8 | pkt[h - 1]);
        if ((pkt[0] & 0x20) && len) { size_t pad = plain[len - 1]; if (pad > len) continue; len -= pad; }
        if (skip >= len) continue;
        uint32_t ssrc = (uint32_t)pkt[8] << 24 | pkt[9] << 16 | pkt[10] << 8 | pkt[11];
        VPeer *p = peer_for(ssrc);
        if (!p) continue;
        const uint8_t *frame = plain + skip;
        size_t flen = len - skip;
        int silence = flen == 3 && frame[0] == 0xF8 && frame[1] == 0xFF && frame[2] == 0xFE;
        if (V.version > 0 && !silence) {
            size_t got = 0;
            if (daveDecryptorDecrypt(p->dave, DAVE_MEDIA_TYPE_AUDIO, frame, flen, opus, sizeof opus, &got) !=
                DAVE_DECRYPTOR_RESULT_CODE_SUCCESS) continue;
            frame = opus; flen = got;
        }
        uint16_t seq = (uint16_t)(pkt[2] << 8 | pkt[3]);
        uint16_t gap = (uint16_t)(seq - p->seq);
        if (p->seen && (!gap || gap > 0x8000)) continue; /* late or repeated */
        int16_t pcm[V_FRAME * 6];
        for (int i = 1; p->seen && i < gap && gap <= 4; i++) { /* conceal short losses */
            int c = opus_decode(p->dec, NULL, 0, pcm, V_FRAME, 0);
            if (c > 0) peer_push(p, pcm, c);
        }
        p->seq = seq; p->seen = 1;
        int got = opus_decode(p->dec, frame, (int)flen, pcm, V_FRAME * 6, 0);
        if (got > 0) peer_push(p, pcm, got);
    }
}

static void udp_audio(OpusEncoder *oe, const uint8_t *opus, int n) {
    uint8_t body[1500], pkt[1600];
    const uint8_t *frame = opus;
    size_t len = n;
    (void)oe;
    if (V.version > 0) { /* never send a frame that is not end-to-end encrypted */
        if (!daveEncryptorHasKeyRatchet(V.enc) ||
            daveEncryptorEncrypt(V.enc, DAVE_MEDIA_TYPE_AUDIO, V.ssrc, opus, n, body, sizeof body, &len) !=
                DAVE_ENCRYPTOR_RESULT_CODE_SUCCESS) return;
        frame = body;
    }
    uint8_t h[12] = {0x80, 0x78, V.rtp_seq >> 8, V.rtp_seq & 255, V.ts >> 24, V.ts >> 16, V.ts >> 8, V.ts,
                     V.ssrc >> 24, V.ssrc >> 16, V.ssrc >> 8, V.ssrc};
    uint8_t ctr[4] = {V.counter >> 24, V.counter >> 16, V.counter >> 8, V.counter};
    memcpy(pkt, h, 12);
    if (!gcm(1, V.key, ctr, h, 12, frame, (int)len, pkt + 12, pkt + 12 + len)) return;
    memcpy(pkt + 28 + len, ctr, 4);
    send(V.udp, pkt, len + 32, 0);
    V.rtp_seq++; V.counter++;
}

/* ----------------------------- voice gateway ------------------------------ */
static int v_send(const void *data, size_t len, unsigned flags) {
    size_t done = 0;
    Uint32 start = SDL_GetTicks();
    while (done < len) {
        size_t sent = 0;
        CURLcode rc = curl_ws_send(V.ws, (const char *)data + done, len - done, &sent, 0, flags);
        done += sent;
        if ((rc != CURLE_OK && rc != CURLE_AGAIN) || SDL_GetTicks() - start > 5000) return 0;
        if (done < len) SDL_Delay(5);
    }
    return 1;
}
static void v_json(const char *fmt, ...) {
    char s[1024];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(s, sizeof s, fmt, a);
    va_end(a);
    if (n > 0 && n < (int)sizeof s && !v_send(s, n, CURLWS_TEXT)) voice_fail("Lost the voice server.");
}
static void v_binary(int op, const uint8_t *p, size_t n) {
    uint8_t *m = malloc(n + 1);
    if (!m) return;
    m[0] = op; memcpy(m + 1, p, n);
    if (!v_send(m, n + 1, CURLWS_BINARY)) voice_fail("Lost the voice server.");
    free(m);
}
static void speaking(int on) { v_json("{\"op\":5,\"d\":{\"speaking\":%d,\"delay\":0,\"ssrc\":%u}}", on, V.ssrc); }

static void key_package(void) {
    uint8_t *kp = NULL;
    size_t len = 0;
    if (!V.dave) return;
    daveSessionGetMarshalledKeyPackage(V.dave, &kp, &len);
    if (kp) { v_binary(26, kp, len); daveFree(kp); }
}
static void mls_failed(const char *source, const char *reason, void *u) { (void)u; plog("voice: MLS %s: %s", source, reason); }
static void dave_start(int version) {
    V.version = V.pending = version;
    V.grouped = 0;
    if (V.dave) { daveSessionDestroy(V.dave); V.dave = NULL; }
    daveEncryptorSetPassthroughMode(V.enc, version <= 0);
    if (version > 0) {
        V.dave = daveSessionCreate(NULL, "", mls_failed, NULL);
        if (!V.dave) { voice_fail("Could not start call encryption."); return; }
        daveSessionInit(V.dave, (uint16_t)version, strtoull(V.channel, NULL, 10), g_me_id);
        if (V.ext_len) daveSessionSetExternalSender(V.dave, V.ext, V.ext_len);
    }
    rekey();
}
static size_t roster(const char *ids[V_USERS + 1]) {
    size_t n = 0;
    for (int i = 0; i < V.nusers; i++) if (strcmp(V.users[i], g_me_id)) ids[n++] = V.users[i];
    ids[n++] = g_me_id;
    return n;
}
static void roster_add(const char *id) {
    for (int i = 0; i < V.nusers; i++) if (!strcmp(V.users[i], id)) return;
    if (*id && V.nusers < V_USERS) { COPY(V.users[V.nusers], id); V.nusers++; }
}

static void v_binary_in(const uint8_t *m, size_t len) {
    if (len < 3) return;
    V.seq_ack = m[0] << 8 | m[1];
    int op = m[2];
    const uint8_t *p = m + 3;
    size_t n = len - 3;
    const char *ids[V_USERS + 1];
    if (op == 25) {
        if (n <= sizeof V.ext) { memcpy(V.ext, p, n); V.ext_len = n; }
        if (V.dave) daveSessionSetExternalSender(V.dave, p, n);
    } else if (op == 27 && V.dave) { /* proposals: answer with a commit */
        uint8_t *out = NULL;
        size_t out_len = 0, k = roster(ids);
        daveSessionProcessProposals(V.dave, p, n, ids, k, &out, &out_len);
        if (out && out_len) { v_binary(28, out, out_len); V.grouped = 1; }
        if (out) daveFree(out);
    } else if ((op == 29 || op == 30) && V.dave && n >= 2) {
        int tid = p[0] << 8 | p[1], failed, ignored = 0;
        if (op == 29) {
            DAVECommitResultHandle r = daveSessionProcessCommit(V.dave, p + 2, n - 2);
            failed = !r || daveCommitResultIsFailed(r);
            ignored = r && daveCommitResultIsIgnored(r);
            if (r) daveCommitResultDestroy(r);
        } else {
            size_t k = roster(ids);
            DAVEWelcomeResultHandle r = daveSessionProcessWelcome(V.dave, p + 2, n - 2, ids, k);
            failed = !r;
            if (r) daveWelcomeResultDestroy(r);
        }
        if (failed) { /* ask to be added again, a few times */
            if (V.readds++ < 3) v_json("{\"op\":31,\"d\":{\"transition_id\":%d}}", tid);
            else voice_fail("Call encryption could not be set up.");
            return;
        }
        int first = !V.grouped;
        if (!ignored) V.readds = 0;
        V.grouped = 1;
        if (tid) v_json("{\"op\":23,\"d\":{\"transition_id\":%d}}", tid);
        if (!tid || first) rekey(); /* otherwise on op 22 */
    }
}

static void udp_setup(const J *d) {
    int chosen = 0;
    const J *modes = j_get(d, "modes");
    for (const J *m = modes ? modes->child : NULL; m; m = m->next)
        chosen |= m->str && !strcmp(m->str, "aead_aes256_gcm_rtpsize");
    V.ssrc = (uint32_t)strtoul(j_s(d, "ssrc"), NULL, 10);
    struct sockaddr_in to = {0};
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)atoi(j_s(d, "port")));
    if (!chosen || inet_pton(AF_INET, j_s(d, "ip"), &to.sin_addr) != 1) { voice_fail("The voice server offered nothing usable."); return; }
    V.udp = socket(AF_INET, SOCK_DGRAM, 0);
    struct timeval tv = {0, 500000};
    uint8_t ask[74] = {0, 1, 0, 70, V.ssrc >> 24, V.ssrc >> 16, V.ssrc >> 8, V.ssrc}, got[128];
    if (V.udp < 0 || connect(V.udp, (struct sockaddr *)&to, sizeof to)) { voice_fail("Could not open the voice connection."); return; }
    setsockopt(V.udp, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (int i = 0; i < 6 && !atomic_load(&g_vstop); i++) { /* ask for our public address */
        send(V.udp, ask, sizeof ask, 0);
        if (recv(V.udp, got, sizeof got, 0) == 74 && got[1] == 2 && !got[71]) {
            char esc[384];
            json_escape((char *)got + 8, esc);
            v_json("{\"op\":1,\"d\":{\"protocol\":\"udp\",\"data\":{\"address\":\"%s\",\"port\":%d,\"mode\":\"aead_aes256_gcm_rtpsize\"}}}",
                   esc, got[72] << 8 | got[73]);
            return;
        }
    }
    voice_fail("No reply from the voice server (network may block UDP).");
}

static void v_text(const char *s) {
    J *m = j_parse(s);
    if (!m) return;
    int op = atoi(j_s(m, "op"));
    const J *d = j_get(m, "d");
    if (*j_s(m, "seq")) V.seq_ack = atoll(j_s(m, "seq"));
    if (op == 8) {
        int ms = (int)atof(j_s(d, "heartbeat_interval"));
        V.hb_every = ms < 1000 ? 1000 : ms;
        V.hb_next = SDL_GetTicks() + V.hb_every;
        V.hb_acked = 1;
        char tok[768], sess[576];
        json_escape(V.token, tok); json_escape(V.session, sess);
        v_json("{\"op\":0,\"d\":{\"server_id\":\"%s\",\"user_id\":\"%s\",\"session_id\":\"%s\",\"token\":\"%s\",\"max_dave_protocol_version\":%d}}",
               V.guild[0] ? V.guild : V.channel, g_me_id, sess, tok, daveMaxSupportedProtocolVersion());
    } else if (op == 6) V.hb_acked = 1;
    else if (op == 2) udp_setup(d);
    else if (op == 4) {
        const J *k = j_get(d, "secret_key");
        int n = 0;
        for (const J *b = k ? k->child : NULL; b && n < 32; b = b->next) V.key[n++] = b->str ? atoi(b->str) : 0;
        if (n != 32) voice_fail("The voice server sent a bad key.");
        else {
            dave_start(atoi(j_s(d, "dave_protocol_version")));
            V.ready = 1;
            key_package();
            atomic_store(&g_vstate, VC_ON);
            atomic_store(&g_dirty, 1);
            plog("voice: connected, encryption version %d", V.version);
            if (!atomic_load(&g_vmuted)) speaking(1);
        }
    } else if (op == 5) peer_map((uint32_t)strtoul(j_s(d, "ssrc"), NULL, 10), j_s(d, "user_id"));
    else if (op == 11) {
        const J *u = j_get(d, "user_ids");
        for (const J *x = u ? u->child : NULL; x; x = x->next) if (x->str) roster_add(x->str);
    } else if (op == 13) {
        const char *who = j_s(d, "user_id");
        for (int i = 0; i < V.nusers; i++) if (!strcmp(V.users[i], who)) { memcpy(V.users[i], V.users[--V.nusers], 24); break; }
        for (int i = 0; i < V_PEERS; i++) if (g_peer[i].ssrc && !strcmp(g_peer[i].user, who)) peer_free(&g_peer[i]);
    } else if (op == 21) {
        int tid = atoi(j_s(d, "transition_id"));
        V.pending = atoi(j_s(d, "protocol_version"));
        if (!tid) { V.version = V.pending; daveEncryptorSetPassthroughMode(V.enc, V.version <= 0); rekey(); }
        else v_json("{\"op\":23,\"d\":{\"transition_id\":%d}}", tid);
    } else if (op == 22) {
        V.version = V.pending;
        daveEncryptorSetPassthroughMode(V.enc, V.version <= 0);
        rekey();
    } else if (op == 24 && atoi(j_s(d, "epoch")) == 1) { dave_start(atoi(j_s(d, "protocol_version"))); key_package(); }
    j_free(m);
}

static void voice_run(void) {
    char url[260];
#ifdef VOICE_URL
    snprintf(url, sizeof url, "%s", VOICE_URL); /* the desktop test */
#else
    snprintf(url, sizeof url, "wss://%s/?v=8", V.endpoint);
#endif
    V.ws = curl_easy_init();
    if (!V.ws) { voice_fail("Out of memory."); return; }
    console_curl_setup(V.ws);
    curl_easy_setopt(V.ws, CURLOPT_URL, url);
    curl_easy_setopt(V.ws, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(V.ws, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(V.ws, CURLOPT_NOSIGNAL, 1L);
    if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(V.ws, CURLOPT_CAINFO, CA_FILE);
    if (curl_easy_perform(V.ws) != CURLE_OK) { voice_fail("Could not reach the voice server."); return; }

    int err, muted = atomic_load(&g_vmuted), tail = 0;
    OpusEncoder *oe = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &err);
    V.enc = daveEncryptorCreate();
    SDL_AudioSpec want = {0};
    want.freq = 48000; want.format = AUDIO_S16SYS; want.channels = 1; want.samples = 512; want.callback = mix_audio;
    SDL_AudioDeviceID out = SDL_InitSubSystem(SDL_INIT_AUDIO) ? 0 : SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    static char buf[1 << 16];
    size_t len = 0;
    Uint32 began = SDL_GetTicks(), next_frame = 0;
    if (!oe || !V.enc) voice_fail("Out of memory.");
    else if (!out) voice_fail("Could not open audio output.");
    else {
        daveEncryptorAssignSsrcToCodec(V.enc, 0, DAVE_CODEC_OPUS);
        SDL_PauseAudioDevice(out, 0);
    }
    int assigned = 0;
    while (!atomic_load(&g_vstop) && !atomic_load(&g_quit)) {
        size_t got = 0;
        const struct curl_ws_frame *meta = NULL;
        CURLcode r = curl_ws_recv(V.ws, buf + len, sizeof buf - len - 1, &got, &meta);
        if (r == CURLE_OK && meta) {
            if (meta->flags & CURLWS_CLOSE) {
                int code = got >= 2 ? (unsigned char)buf[len] << 8 | (unsigned char)buf[len + 1] : 0;
                char why[80];
                snprintf(why, sizeof why, "The voice server ended the call (code %d).", code);
                voice_fail(why);
                break;
            }
            if (meta->flags & (CURLWS_TEXT | CURLWS_BINARY | CURLWS_CONT)) {
                len += got;
                if (!meta->bytesleft && !(meta->flags & CURLWS_CONT)) {
                    buf[len] = 0;
                    if (meta->flags & CURLWS_BINARY) v_binary_in((uint8_t *)buf, len);
                    else v_text(buf);
                    len = 0;
                } else if (len >= sizeof buf - 1) { voice_fail("Voice message too large."); break; }
            }
        } else if (r != CURLE_AGAIN) { voice_fail("Lost the voice server."); break; }
        Uint32 now = SDL_GetTicks();
        if (V.ssrc && !assigned) { daveEncryptorAssignSsrcToCodec(V.enc, V.ssrc, DAVE_CODEC_OPUS); assigned = 1; }
        if (V.hb_every && SDL_TICKS_PASSED(now, V.hb_next)) {
            if (!V.hb_acked) { voice_fail("The voice server stopped answering."); break; }
            V.hb_acked = 0; V.hb_next = now + V.hb_every;
            v_json("{\"op\":3,\"d\":{\"t\":%u,\"seq_ack\":%lld}}", now, V.seq_ack);
        }
        if (!V.ready) {
            if (now - began > 20000) { voice_fail("Joining timed out."); break; }
            SDL_Delay(10);
            continue;
        }
        udp_receive();
        if (muted != atomic_load(&g_vmuted)) {
            muted = !muted;
            speaking(!muted);
            if (muted) tail = 5; /* five silent frames end the talk cleanly */
        }
        int16_t pcm[V_FRAME];
        int have = 0;
        pthread_mutex_lock(&g_mic_lock);
        if (g_mic_n >= V_FRAME) {
            memcpy(pcm, g_mic, sizeof pcm);
            g_mic_n -= V_FRAME;
            memmove(g_mic, g_mic + V_FRAME, g_mic_n * 2);
            have = 1;
        }
        pthread_mutex_unlock(&g_mic_lock);
        if (have) {
            uint8_t opus[1000];
            int n = muted ? 0 : opus_encode(oe, pcm, V_FRAME, opus, sizeof opus);
            if (n > 0) udp_audio(oe, opus, n);
            V.ts += V_FRAME;
        }
        if (tail && SDL_TICKS_PASSED(now, next_frame)) {
            static const uint8_t hush[3] = {0xF8, 0xFF, 0xFE};
            udp_audio(oe, hush, 3);
            V.ts += V_FRAME; tail--; next_frame = now + 20;
        }
        SDL_Delay(4);
    }
    if (out) SDL_CloseAudioDevice(out);
    if (oe) opus_encoder_destroy(oe);
}

static void *voice_thread(void *arg) {
    (void)arg;
    pthread_t mic;
    int have_mic = !pthread_create(&mic, NULL, mic_thread, NULL);
    voice_run();
    atomic_store(&g_vstop, 1);
    if (have_mic) pthread_join(mic, NULL);
    for (int i = 0; i < V_PEERS; i++) peer_free(&g_peer[i]);
    if (V.enc) daveEncryptorDestroy(V.enc);
    if (V.dave) daveSessionDestroy(V.dave);
    if (V.udp >= 0) close(V.udp);
    if (V.ws) curl_easy_cleanup(V.ws);
    V.enc = NULL; V.dave = NULL; V.ws = NULL; V.udp = -1;
    if (atomic_load(&g_vstate) != VC_FAILED) atomic_store(&g_vstate, VC_OFF);
    atomic_store(&g_vrunning, 0);
    atomic_store(&g_dirty, 1);
    return NULL;
}
/* Starts the audio side once Discord has given the call's server. */
static void voice_start(const char *guild, const char *channel, const char *session, const char *token, const char *endpoint) {
    if (atomic_load(&g_vrunning)) return;
    memset(&V, 0, sizeof V);
    V.udp = -1; V.seq_ack = -1;
    COPY(V.guild, guild); COPY(V.channel, channel); COPY(V.session, session);
    COPY(V.token, token); COPY(V.endpoint, endpoint);
    g_mic_n = 0;
    atomic_store(&g_vstop, 0);
    atomic_store(&g_vsecure, 0);
    atomic_store(&g_vrunning, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, voice_thread, NULL)) { atomic_store(&g_vrunning, 0); voice_fail("Could not start the call."); }
    else pthread_detach(t);
}
