// The in-game menu's keys as one bit each: what Overlay hands its frames
// (the held keys) and the keyboard (MenuKeyboard). The same bits as
// melonds-nano's menu keys, ZL and ZR added for the long lists.

#ifndef AZAHAR_NANO_MENUKEYS_H
#define AZAHAR_NANO_MENUKEYS_H

#include <stdint.h>

namespace azahar_nano
{

enum MenuKey : uint32_t
{
    kKeyA = 1u << 0, kKeyB = 1u << 1, kKeySelect = 1u << 2, kKeyStart = 1u << 3,
    kKeyRight = 1u << 4, kKeyLeft = 1u << 5, kKeyUp = 1u << 6, kKeyDown = 1u << 7,
    kKeyR = 1u << 8, kKeyL = 1u << 9, kKeyX = 1u << 10, kKeyY = 1u << 11,
    kKeyZL = 1u << 12, kKeyZR = 1u << 13,
};

}

#endif // AZAHAR_NANO_MENUKEYS_H
