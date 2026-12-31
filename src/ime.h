/* The console's own keyboard (libSceImeDialog). Struct layout as used by the
 * PS5 SDL2 port and confirmed on hardware by ProsperoWeb. */
#include <stdint.h>
typedef struct {
    int32_t userId, type; uint64_t languages; int32_t enterLabel, inputMethod;
    void *filter; uint32_t option, maxLen; uint16_t *buf; float x, y;
    int32_t halign, valign; const uint16_t *placeholder, *title; int8_t reserved[16];
} ImeParam;
_Static_assert(sizeof(ImeParam) == 96, "IME param layout");
typedef struct { int32_t endStatus; int8_t reserved[12]; } ImeResult;
int sceImeDialogInit(const ImeParam *, const void *);
int sceImeDialogGetStatus(void);
int sceImeDialogGetResult(ImeResult *);
int sceImeDialogTerm(void);
int sceUserServiceInitialize(void *);
int sceUserServiceGetForegroundUser(int32_t *);
int sceUserServiceGetInitialUser(int32_t *);

#define IME_MAX 2000
static uint16_t ime_buf[IME_MAX + 1], ime_title[128];

static void to_u16(const char *s, uint16_t *o, int max) {
    const unsigned char *p = (const unsigned char *)s; int n = 0;
    while (*p && n + 2 < max) {
        uint32_t c = *p++; int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        while (more-- && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 63);
        if (c > 0xFFFF) { c -= 0x10000; o[n++] = (uint16_t)(0xD800 | c >> 10); c = 0xDC00 | (c & 0x3FF); }
        o[n++] = (uint16_t)c;
    }
    o[n] = 0;
}
static void from_u16(const uint16_t *s, char *o, size_t max) {
    size_t n = 0;
    while (*s && n + 5 < max) {
        uint32_t c = *s++;
        if (c >= 0xD800 && c < 0xDC00 && *s) c = 0x10000 + ((c - 0xD800) << 10) + (*s++ - 0xDC00);
        if (c < 0x80) o[n++] = (char)c;
        else if (c < 0x800) { o[n++] = (char)(0xC0 | c >> 6); o[n++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { o[n++] = (char)(0xE0 | c >> 12); o[n++] = (char)(0x80 | (c >> 6 & 63)); o[n++] = (char)(0x80 | (c & 63)); }
        else { o[n++] = (char)(0xF0 | c >> 18); o[n++] = (char)(0x80 | (c >> 12 & 63)); o[n++] = (char)(0x80 | (c >> 6 & 63)); o[n++] = (char)(0x80 | (c & 63)); }
    }
    o[n] = 0;
}
/* 0 on success, otherwise the Sony error code. */
static int ime_open(const char *title, const char *draft) {
    int32_t user = 0;
    sceUserServiceInitialize(NULL);
    if (sceUserServiceGetForegroundUser(&user) != 0) sceUserServiceGetInitialUser(&user);
    to_u16(title, ime_title, 128);
    to_u16(draft, ime_buf, IME_MAX + 1);
    ImeParam p = {0};
    p.userId = user; p.maxLen = IME_MAX; p.buf = ime_buf; p.title = ime_title;
    p.x = 960; p.y = 540; p.halign = 1; p.valign = 1;
    return sceImeDialogInit(&p, NULL);
}
/* -1 still open, 1 confirmed, 0 cancelled. Fills out with the typed text. */
static int ime_poll(char *out, size_t max, int sdl_saw_return) {
    int st = sceImeDialogGetStatus();
    if (st == 1) return -1;
    int ok = sdl_saw_return;
    if (st == 2) {
        ImeResult r = {0};
        ok = sceImeDialogGetResult(&r) == 0 && r.endStatus == 0;
        sceImeDialogTerm();
    }
    from_u16(ime_buf, out, max);
    return ok;
}
