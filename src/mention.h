/* Mentions, both directions.
 *
 * Incoming <@user>, <@&role>, <#channel> and @everyone are stored in the message
 * text as MARK_ON + label + MARK_OFF, and drawn as Discord-style pills.
 * Outgoing "@username" and "#channel-name" typed on the keyboard are turned back
 * into <@id> and <#id>, so Discord shows and pings them properly. */
#define MARK_ON  '\x01'
#define MARK_OFF '\x02'
#define NBSP "\xc2\xa0" /* keeps a pill on one line */

/* People seen in messages, DMs and the friends list. */
#define MAX_PEOPLE 600
typedef struct { char id[24], name[128], username[64], avatar[48]; } Person;
static Person g_people[MAX_PEOPLE];
static int g_people_count, g_people_next;

static Person *person_by_id(const char *id) {
    for (int i = 0; i < g_people_count; i++) if (!strcmp(g_people[i].id, id)) return &g_people[i];
    return NULL;
}
static void person_add(const J *u) {
    const char *id = j_s(u, "id");
    if (!*id || !*j_s(u, "username")) return;
    Person *p = person_by_id(id);
    if (!p) {
        if (g_people_count < MAX_PEOPLE) p = &g_people[g_people_count++];
        else { p = &g_people[g_people_next]; g_people_next = (g_people_next + 1) % MAX_PEOPLE; }
    }
    snprintf(p->id, sizeof p->id, "%s", id);
    snprintf(p->name, sizeof p->name, "%s", display_name(u));
    snprintf(p->username, sizeof p->username, "%s", j_s(u, "username"));
    snprintf(p->avatar, sizeof p->avatar, "%s", j_s(u, "avatar"));
}

/* Channel and role names, for <#id> and <@&id>. */
#define MAX_NAMES 2000
typedef struct { char id[24], name[100], guild[24]; char role; } Name;
static Name g_names[MAX_NAMES];
static int g_name_count, g_name_next;

static const Name *name_by_id(const char *id, size_t len, int role) {
    for (int i = 0; i < g_name_count; i++)
        if (g_names[i].role == role && strlen(g_names[i].id) == len && !strncmp(g_names[i].id, id, len)) return &g_names[i];
    return NULL;
}
static void name_add(const char *id, const char *name, const char *guild, int role) {
    if (!*id) return;
    Name *n = (Name *)name_by_id(id, strlen(id), role);
    if (!n) {
        if (g_name_count < MAX_NAMES) n = &g_names[g_name_count++];
        else { n = &g_names[g_name_next]; g_name_next = (g_name_next + 1) % MAX_NAMES; }
    }
    snprintf(n->id, sizeof n->id, "%s", id);
    snprintf(n->name, sizeof n->name, "%s", name);
    snprintf(n->guild, sizeof n->guild, "%s", guild);
    n->role = (char)role;
}

static void put(char *out, size_t cap, size_t *n, const char *s, size_t len) {
    if (*n + len < cap) { memcpy(out + *n, s, len); *n += len; out[*n] = 0; }
}
/* A pill: sign is "@" or "#". Spaces become non-breaking so wrapping keeps it whole. */
static void put_pill(char *out, size_t cap, size_t *n, const char *sign, const char *label) {
    if (*n + strlen(label) * 2 + 8 >= cap) return;
    out[(*n)++] = MARK_ON;
    put(out, cap, n, sign, 1);
    for (; *label; label++) {
        if (*label == ' ') put(out, cap, n, NBSP, 2);
        else if ((unsigned char)*label >= 0x20) put(out, cap, n, label, 1);
    }
    out[(*n)++] = MARK_OFF; out[*n] = 0;
}
/* Appends s to out, replacing Discord's <...> codes. mentions is the message's list. */
static void add_text(char *out, size_t cap, const char *s, const J *mentions) {
    size_t n = strlen(out);
    while (*s && n + 8 < cap) {
        const char *end = s[0] == '<' ? strchr(s, '>') : NULL;
        if (end && (s[1] == '@' || s[1] == '#')) {
            int role = s[1] == '@' && s[2] == '&', chan = s[1] == '#';
            const char *id = s + 2 + (role || (!chan && s[2] == '!'));
            size_t len = (size_t)(end - id);
            if (len && len < 24 && strspn(id, "0123456789") == len) {
                if (chan || role) {
                    const Name *x = name_by_id(id, len, role);
                    put_pill(out, cap, &n, chan ? "#" : "@", x ? x->name : chan ? "unknown-channel" : "unknown-role");
                } else {
                    char key[24]; snprintf(key, sizeof key, "%.*s", (int)len, id);
                    const char *who = NULL;
                    for (J *u = mentions ? mentions->child : NULL; u; u = u->next)
                        if (!strcmp(j_s(u, "id"), key)) who = display_name(u);
                    if (!who) { Person *p = person_by_id(key); who = p ? p->name : "unknown-user"; }
                    put_pill(out, cap, &n, "@", who);
                }
                s = end + 1;
                continue;
            }
        }
        /* custom emoji <:name:id> or <a:name:id> */
        if (end && (s[1] == ':' || (s[1] == 'a' && s[2] == ':'))) {
            const char *a = strchr(s, ':'), *b = a ? strchr(a + 1, ':') : NULL;
            if (b && b < end) { put(out, cap, &n, a, (size_t)(b - a) + 1); s = end + 1; continue; }
        }
        if (!strncmp(s, "@everyone", 9)) { put_pill(out, cap, &n, "@", "everyone"); s += 9; continue; }
        if (!strncmp(s, "@here", 5)) { put_pill(out, cap, &n, "@", "here"); s += 5; continue; }
        if (*s != MARK_ON && *s != MARK_OFF) put(out, cap, &n, s, 1);
        s++;
    }
}
static void strip_marks(const char *s, char *out, size_t cap) {
    size_t n = 0;
    for (; *s && n + 1 < cap; s++) if (*s != MARK_ON && *s != MARK_OFF) out[n++] = *s;
    out[n] = 0;
}

static int word_byte(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }
/* Length of name if text starts with it and the name ends there, else 0. */
static size_t starts_with_name(const char *text, const char *name) {
    size_t n = strlen(name);
    if (!n || strncasecmp(text, name, n)) return 0;
    unsigned char next = (unsigned char)text[n];
    if (word_byte(next) || ((next == '.' || next == '-') && word_byte((unsigned char)text[n + 1]))) return 0;
    return n;
}
/* "🎮｜padchat-test" is typed as "#padchat-test". */
static const char *plain_channel(const char *name) {
    const char *p = name;
    while (*p && !isalnum((unsigned char)*p)) p++;
    return *p ? p : name;
}
/* Typed text -> what Discord expects. guild is "" in a DM. Caller frees. */
static char *to_discord(const char *in, const char *guild) {
    size_t cap = strlen(in) * 16 + 64, n = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    out[0] = 0;
    for (const char *s = in; *s; ) {
        int at_start = s == in || !word_byte((unsigned char)s[-1]);
        if (at_start && *s == '@') {
            const Person *best = NULL; size_t len = 0, k;
            for (int i = 0; i < g_people_count; i++)
                if ((k = starts_with_name(s + 1, g_people[i].username)) > len) { len = k; best = &g_people[i]; }
            if (!best) /* display names work too */
                for (int i = 0; i < g_people_count; i++)
                    if ((k = starts_with_name(s + 1, g_people[i].name)) > len) { len = k; best = &g_people[i]; }
            if (best) { n += (size_t)snprintf(out + n, cap - n, "<@%s>", best->id); s += len + 1; continue; }
        }
        if (at_start && *s == '#' && *guild) {
            const Name *best = NULL; size_t len = 0, k;
            for (int i = 0; i < g_name_count; i++) {
                const Name *x = &g_names[i];
                if (x->role || strcmp(x->guild, guild)) continue;
                k = starts_with_name(s + 1, x->name);
                if (!k) k = starts_with_name(s + 1, plain_channel(x->name));
                if (k > len) { len = k; best = x; }
            }
            if (best) { n += (size_t)snprintf(out + n, cap - n, "<#%s>", best->id); s += len + 1; continue; }
        }
        put(out, cap, &n, s, 1);
        s++;
    }
    return out;
}
