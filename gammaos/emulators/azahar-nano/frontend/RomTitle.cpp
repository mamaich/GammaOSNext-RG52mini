// The game's own title (RomName.h): the SMDH in the ROM's ExeFS, read with the home's 3DS ROM
// reader (gammaos-nano NanoCtrRom: the same file layouts and the same Z3DS compressed ROMs the
// home's 3DS theme reads its icons from).
#define LOG_TAG "azahar-nano"

#include "RomName.h"

#include <cstdint>
#include <vector>

#include <log/log.h>

#include "NanoCtrRom.h"

namespace azahar_nano {

static int (*sSmdhFallback)(const char*, uint8_t*, int) = nullptr;

void setSmdhFallback(int (*reader)(const char* romPath, uint8_t* out, int cap)) {
    sSmdhFallback = reader;
}

static std::string readTitle(const std::string& romPath, const std::string& languageCode, bool exact) {
    std::vector<uint8_t> icon, banner;
    uint64_t programId = 0;
    std::string productCode, error;
    if (!android::ctr::readRomExeFs(romPath, &icon, &banner, &programId, &productCode, &error)) {
        // the core's loader reads every format it runs (a bundle ROM among them)
        icon.assign(0x36C0, 0);
        const int size = sSmdhFallback ? sSmdhFallback(romPath.c_str(), icon.data(), (int)icon.size()) : 0;
        if (size < (int)icon.size()) {
            ALOGI("game title: no SMDH in %s (%s)", romPath.c_str(), error.c_str());
            return std::string();
        }
        ALOGI("game title: the SMDH of %s read by the core (%s)", romPath.c_str(), error.c_str());
    }
    return smdhTitle(icon.data(), icon.size(), languageCode, exact);
}

uint64_t romTitleId(const std::string& romPath) {
    std::vector<uint8_t> icon, banner;
    uint64_t programId = 0;
    std::string productCode, error;
    if (!android::ctr::readRomExeFs(romPath, &icon, &banner, &programId, &productCode, &error)) return 0;
    return programId;
}

std::string romSmdhTitle(const std::string& romPath, const std::string& languageCode) {
    return readTitle(romPath, languageCode, false);
}

std::string romSmdhTitleExact(const std::string& romPath, const std::string& languageCode) {
    return readTitle(romPath, languageCode, true);
}

}  // namespace azahar_nano
