// GammaOS 3DS input latency test.
//
// Every frame, right after the vblank, the buttons and the touchscreen are read and both screens
// are painted solid: white while any button is held, red while the touchscreen is touched, black
// otherwise. The picture goes up on the next vblank, the shortest input-to-screen path a 3DS game
// can have (one frame), so anything a measurement finds beyond it is the emulator and the display
// path. Pair with azahar-nano's latency probe (sys.gammaos.azahar_nano.lat_probe=1): the scene is
// static between presses and the response is screen wide.
#include <3ds.h>
#include <string.h>

static void fill(gfxScreen_t scr, u8 r, u8 g, u8 b) {
    u16 w, h;
    u8* fb = gfxGetFramebuffer(scr, GFX_LEFT, &w, &h);   // BGR8, w x h (the screens are rotated)
    const size_t n = (size_t)w * h;
    if (r == g && g == b) { memset(fb, r, n * 3); return; }
    for (size_t i = 0; i < n; i++) { fb[i * 3] = b; fb[i * 3 + 1] = g; fb[i * 3 + 2] = r; }
}

int main(void) {
    gfxInitDefault();
    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);
    const u32 kButtons = KEY_A | KEY_B | KEY_X | KEY_Y | KEY_L | KEY_R | KEY_ZL | KEY_ZR |
                         KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT | KEY_SELECT;
    while (aptMainLoop()) {
        gspWaitForVBlank();
        hidScanInput();
        const u32 held = hidKeysHeld();
        if ((held & KEY_START) && (held & KEY_SELECT)) break;   // Start + Select quits
        u8 r = 0, g = 0, b = 0;
        if (held & KEY_TOUCH) { r = 255; }
        else if (held & kButtons) { r = g = b = 255; }
        fill(GFX_TOP, r, g, b);
        fill(GFX_BOTTOM, r, g, b);
        gfxFlushBuffers();
        gfxSwapBuffers();
    }
    gfxExit();
    return 0;
}
