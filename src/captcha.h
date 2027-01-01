/* Lets the person answer Discord's CAPTCHA during QR login. The console's local
 * web server shows the challenge on their phone and hands the answer back. */
static pthread_mutex_t g_cap_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int id, waiting;
    char sitekey[64], rqdata[4096], answer[8192];
} g_cap;

/* These values go into a script on the page, so allow only token characters. */
static int captcha_safe(const char *s) {
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("+/=-_.", *s)) return 0;
    return 1;
}

/* Starts waiting for an answer. 0 = the challenge can't be shown. */
static int captcha_begin(const char *sitekey, const char *rqdata) {
    if (!*sitekey || !captcha_safe(sitekey) || !captcha_safe(rqdata)
        || strlen(sitekey) >= sizeof g_cap.sitekey || strlen(rqdata) >= sizeof g_cap.rqdata) return 0;
    pthread_mutex_lock(&g_cap_lock);
    g_cap.id++;
    g_cap.waiting = 1;
    g_cap.answer[0] = 0;
    strcpy(g_cap.sitekey, sitekey);
    strcpy(g_cap.rqdata, rqdata);
    pthread_mutex_unlock(&g_cap_lock);
    return 1;
}

/* 1 = copied the answer to out. */
static int captcha_take(char *out, size_t cap) {
    pthread_mutex_lock(&g_cap_lock);
    int ok = g_cap.answer[0] != 0;
    if (ok) { snprintf(out, cap, "%s", g_cap.answer); g_cap.answer[0] = 0; g_cap.waiting = 0; }
    pthread_mutex_unlock(&g_cap_lock);
    return ok;
}

static void captcha_end(void) {
    pthread_mutex_lock(&g_cap_lock);
    g_cap.waiting = 0;
    pthread_mutex_unlock(&g_cap_lock);
}

static void captcha_page(int fd) {
    static char page[8192];
    pthread_mutex_lock(&g_cap_lock);
    const char *head = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Cache-Control: no-store\r\n\r\n<!doctype html><meta name='viewport' "
        "content='width=device-width,initial-scale=1'><body style='background:#0c0e14;"
        "color:#eee;font-family:sans-serif;padding:24px'><h2>PadChat CAPTCHA</h2>";
    int n;
    if (!g_cap.waiting)
        n = snprintf(page, sizeof page, "%s<p>No CAPTCHA is waiting. Check your TV.</p>", head);
    else
        n = snprintf(page, sizeof page,
            "%s<p id='s'>Solve the check below.</p><div id='c'></div>"
            "<form id='f' method='POST' action='/captcha'>"
            "<input type='hidden' name='i' value='%d'><input type='hidden' name='k' id='k'></form>"
            "<script>function say(t){document.getElementById('s').textContent=t}"
            "function go(){var w=hcaptcha.render('c',{sitekey:'%s',theme:'dark',"
            "callback:function(t){document.getElementById('k').value=t;"
            "document.getElementById('f').submit()},"
            "'error-callback':function(e){say('CAPTCHA error: '+e)}});"
            "var d='%s';if(d)hcaptcha.setData(w,{rqdata:d})}</script>"
            "<script src='https://js.hcaptcha.com/1/api.js?onload=go&render=explicit' "
            "onerror=\"say('Could not load hCaptcha. Check the phone connection.')\" async></script>",
            head, g_cap.id, g_cap.sitekey, g_cap.rqdata);
    if (n > 0 && n < (int)sizeof page) write(fd, page, (size_t)n);
    pthread_mutex_unlock(&g_cap_lock);
}

/* Form body "i=<id>&k=<answer>". */
static void captcha_submit(int fd, char *body) {
    char *i = strstr(body, "i="), *k = strstr(body, "&k=");
    int ok = 0;
    if (i && k) {
        int id = atoi(i + 2);
        k += 3;
        k[strcspn(k, "&")] = 0;
        url_decode(k);
        pthread_mutex_lock(&g_cap_lock);
        /* no line breaks or spaces: the answer is sent back as a header */
        if (g_cap.waiting && id == g_cap.id && *k && captcha_safe(k) && strlen(k) < sizeof g_cap.answer) {
            strcpy(g_cap.answer, k);
            ok = 1;
        }
        pthread_mutex_unlock(&g_cap_lock);
    }
    const char *msg = ok
        ? "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<h2>Sent. Check your TV.</h2>"
        : "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<h2>Not accepted. Check your TV.</h2>";
    write(fd, msg, strlen(msg));
}

