// OXOS's look for its apps on XODK's widgets (<xodk/ui/ui.hpp>): XODK's plain theme in OXOS's colours (its boot splash's palette), the grid and sparks
// behind every screen, scanlines and darker sides over it, and every label in capitals. An app passes it to xodk::ui::Open.
#pragma once

#include <xodk/ui/ui.hpp>

namespace oxos_theme {

[[nodiscard]] inline xodk::ui::Theme Make() {
    namespace ui = xodk::ui;
    ui::Theme theme = ui::PlainTheme();
    theme.accent = ui::MakeColour(0x8BE31F);
    theme.accentLight = ui::MakeColour(0xC9F58A);
    theme.accentPale = ui::MakeColour(0xF4FFE6);
    theme.accentDark = ui::MakeColour(0x3C7A0C);
    theme.accentDeep = ui::MakeColour(0x0B1F04);
    theme.textOnAccent = ui::MakeColour(0x061204);
    theme.text = ui::MakeColour(0xE6F2DE);
    theme.dimText = ui::MakeColour(0x8FA58A);
    theme.warning = ui::MakeColour(0xFFC23D);
    theme.error = ui::MakeColour(0xFF6A5C);
    theme.metal = ui::MakeColour(0x5E6B58);
    theme.panelTop = ui::MakeColour(0x0B1A0E, 0.82f);
    theme.panelBottom = ui::MakeColour(0x030805, 0.9f);
    theme.plateTop = ui::MakeColour(0x14301A);
    theme.plateBottom = ui::MakeColour(0x0A1A0E);
    theme.track = ui::MakeColour(0x1E261C);
    theme.headingPlate = ui::MakeColour(0x07110A);
    theme.capitals = true;
    theme.background = ui::Background::GRID;
    theme.backgroundTop = ui::MakeColour(0x010402);
    theme.backgroundBottom = ui::MakeColour(0x061A0B);
    theme.scanlines = true;
    theme.darkSides = true;
    return theme;
}

} // namespace oxos_theme
