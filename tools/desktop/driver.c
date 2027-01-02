/* Presses a virtual controller from a script and saves screenshots.
 * Linked with --wrap=SDL_Delay,--wrap=SDL_RenderPresent. Script in $PADCHAT_SCRIPT:
 *   wait MS | press NAME | type TEXT | enter | shot FILE.bmp | mark TEXT | quit */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void __real_SDL_Delay(Uint32 ms);
void __real_SDL_RenderPresent(SDL_Renderer *r);
static SDL_Surface *last;
static SDL_threadID main_id;
__attribute__((constructor)) static void remember(void) { main_id = SDL_ThreadID(); }
void __wrap_SDL_RenderPresent(SDL_Renderer *r) {
    if (!last) last = SDL_CreateRGBSurfaceWithFormat(0, 1920, 1080, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_RenderReadPixels(r, NULL, SDL_PIXELFORMAT_ARGB8888, last->pixels, last->pitch);
    __real_SDL_RenderPresent(r);
}
static const struct { const char *n; int b; } NAMES[] = {
    {"cross", SDL_CONTROLLER_BUTTON_A}, {"circle", SDL_CONTROLLER_BUTTON_B}, {"square", SDL_CONTROLLER_BUTTON_X},
    {"triangle", SDL_CONTROLLER_BUTTON_Y}, {"options", SDL_CONTROLLER_BUTTON_START}, {"l1", SDL_CONTROLLER_BUTTON_LEFTSHOULDER}, {"r1", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER}, {"up", SDL_CONTROLLER_BUTTON_DPAD_UP},
    {"down", SDL_CONTROLLER_BUTTON_DPAD_DOWN}, {"left", SDL_CONTROLLER_BUTTON_DPAD_LEFT}, {"right", SDL_CONTROLLER_BUTTON_DPAD_RIGHT}};
void __wrap_SDL_Delay(Uint32 ms) {
    __real_SDL_Delay(ms);
    if (SDL_ThreadID() != main_id || !SDL_WasInit(SDL_INIT_GAMECONTROLLER)) return;
    static SDL_Joystick *js; static FILE *f; static Uint32 until; static int held = -1;
    if (!js) {
        int i = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
        js = SDL_JoystickOpen(i);
        f = fopen(getenv("PADCHAT_SCRIPT"), "r");
        until = SDL_GetTicks() + 300;
    }
    if (!f || !SDL_TICKS_PASSED(SDL_GetTicks(), until)) return;
    if (held >= 0) { SDL_JoystickSetVirtualButton(js, held, 0); held = -1; until = SDL_GetTicks() + 90; return; }
    char line[512], *arg;
    if (!fgets(line, sizeof line, f)) return;
    line[strcspn(line, "\n")] = 0;
    arg = strchr(line, ' ');
    if (arg) *arg++ = 0;
    if (!strcmp(line, "wait")) until = SDL_GetTicks() + atoi(arg);
    else if (!strcmp(line, "press")) {
        for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
            if (!strcmp(arg, NAMES[i].n)) { held = NAMES[i].b; SDL_JoystickSetVirtualButton(js, held, 1); }
        until = SDL_GetTicks() + 90;
    } else if (!strcmp(line, "type")) {
        SDL_Event e = {0}; e.type = SDL_TEXTINPUT; snprintf(e.text.text, sizeof e.text.text, "%s", arg); SDL_PushEvent(&e);
    } else if (!strcmp(line, "enter")) {
        SDL_Event e = {0}; e.type = SDL_KEYDOWN; e.key.keysym.sym = SDLK_RETURN; SDL_PushEvent(&e);
        until = SDL_GetTicks() + 100;
    } else if (!strcmp(line, "shot") && last) SDL_SaveBMP(last, arg);
    else if (!strcmp(line, "mark")) printf("MARK %u %s\n", SDL_GetTicks(), arg), fflush(stdout);
    else if (!strcmp(line, "quit")) { SDL_Event e = {0}; e.type = SDL_QUIT; SDL_PushEvent(&e); }
}
