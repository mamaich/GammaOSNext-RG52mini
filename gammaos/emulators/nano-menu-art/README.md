# In-game menu art of the nano emulators

melonds-nano, retroarch-nano (its in-game menu, `src/igm`) and azahar-nano from 1.0.9 on draw
their menus with an art pack, `ui_<height>.pack`, from `/system/etc/melonds-nano/menu` (azahar-nano
also looks in `/system/etc/azahar-nano/menu`). The author's packs are not part of the published
GammaOS 1.5.1 sources, so GammaOS Next for RG52 Mini makes its own here.

- `make_packs.py` writes the packs: text in Roboto (`external/roboto-fonts/Roboto-Regular.ttf`,
  the variable font, at each role's weight), icons from Material Symbols Outlined. The file
  format is described at the top of the script.
- `check_pack.py` reads packs the way the emulators do and checks every table.
- `menu/` holds the packs the image installs (`device/rg52mini/rg52mini.mk`): 480 lines for the
  RG52 Mini panel, 720 and 1080 for HDMI.

To make them again:

    B=https://raw.githubusercontent.com/google/material-design-icons/master/variablefont
    curl -fsSL -o MaterialSymbolsOutlined.ttf "$B/MaterialSymbolsOutlined%5BFILL%2CGRAD%2Copsz%2Cwght%5D.ttf"
    curl -fsSL -o MaterialSymbolsOutlined.codepoints "$B/MaterialSymbolsOutlined%5BFILL%2CGRAD%2Copsz%2Cwght%5D.codepoints"
    python3 make_packs.py --roboto ../../../external/roboto-fonts/Roboto-Regular.ttf \
        --symbols MaterialSymbolsOutlined.ttf --codepoints MaterialSymbolsOutlined.codepoints \
        --out menu 480 720 1080
    python3 check_pack.py menu/*.pack

Licenses: Roboto and Material Symbols are under the Apache License 2.0
(`external/roboto-fonts/NOTICE`, `LICENSE.material-symbols`). The scripts are part of GammaOS Next.

This is a first, rough version (owner's decision of 16.12.2026: make our own, refine later).
