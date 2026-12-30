// OXOS's look for its apps on XODK's widgets (<xodk/ui/ui.hpp>): flat surfaces in OXOS's colours (its boot splash's palette) on a plain dark green
// background, with one-unit edges, no glows, no gradients and no animation of the selection, every label in capitals, in OXOS's font. An app
// passes Make() to xodk::ui::Open and then calls LoadFonts().
#pragma once

#include <xodk/graphics/canvas.hpp>
#include <xodk/input/gamepad.hpp>
#include <xodk/ui/ui.hpp>

#include <optional>

namespace oxos_theme {

// The flat surfaces' colours beside the theme's own.
inline constexpr uint32_t BACKGROUND_TOP = 0x0F1A12;     // the screen's top
inline constexpr uint32_t BACKGROUND_BOTTOM = 0x0F1A12;  // and its bottom
inline constexpr uint32_t PANEL_FILL = 0x1A241C;      // panels, dialogs and the selected tab
inline constexpr uint32_t PANEL_EDGE = 0x34423A;      // their edges, and those of unlit controls
inline constexpr uint32_t CONTROL_FILL = 0x162218;    // unlit buttons, keys, pills and selectors
inline constexpr uint32_t LOGO_WHITE = 0xC2CCC4;         // the logos' letters, and a screen's title
inline constexpr uint32_t LOGO_GREEN = 0x459936;         // the logos' X: the accent
inline constexpr uint32_t TAB_FILL = 0x2A322C;           // a tab that is not selected
inline constexpr uint32_t SELECTED_TAB_FILL = 0x566358;  // the selected tab
inline constexpr uint32_t SELECTION_FILL = 0x283C2A;  // a list's selected row

// Draws every surface flat (Theme::drawSurface): one fill, an edge one unit wide, the accent for what is lit.
[[nodiscard]] inline bool DrawFlatSurface(const xodk::ui::Rect *rect, float radius, xodk::ui::Surface surface, xodk::ui::SurfaceState state, void *)
{
    namespace ui = xodk::ui;
    const ui::Theme &theme = ui::GetTheme();
    const ui::Colour panel = ui::MakeColour(PANEL_FILL);
    const ui::Colour edge = ui::MakeColour(PANEL_EDGE);
    const ui::Colour control = ui::MakeColour(CONTROL_FILL);
    bool lit = state == ui::SurfaceState::LIT || state == ui::SurfaceState::FOCUSED_LIT;
    bool focused = state == ui::SurfaceState::FOCUSED_NORMAL || state == ui::SurfaceState::FOCUSED_LIT;
    switch (surface) {
    case ui::Surface::PANEL:
    case ui::Surface::DIALOG:
        ui::FillRounded(*rect, radius, panel, panel);
        ui::StrokeRounded(*rect, radius, 1, surface == ui::Surface::DIALOG ? theme.accent : edge);
        return true;
    case ui::Surface::TAB:
        {
            // The selected tab a lighter plate than the others, both a unit short of their neighbours and of the panel.
            const ui::Colour plate = ui::MakeColour(lit ? SELECTED_TAB_FILL : TAB_FILL);
            ui::FillRoundedTop(ui::Rect{rect->x + 1, rect->y + 2, rect->w - 2, rect->h - 3}, radius, plate, plate);
        }
        return true;
    case ui::Surface::SELECTION_BAR: {
        const ui::Colour fill = ui::MakeColour(SELECTION_FILL);
        ui::FillDown(*rect, fill, fill);
        ui::FillDown(ui::Rect{rect->x, rect->y, 3, rect->h}, theme.accent, theme.accent);
        return true;
    }
    case ui::Surface::BUTTON:
    case ui::Surface::KEY:
    case ui::Surface::CHOICE:
    case ui::Surface::SELECTOR:
        if (lit) {
            ui::FillRounded(*rect, radius, theme.accent, theme.accent);
        } else {
            ui::FillRounded(*rect, radius, control, control);
            ui::StrokeRounded(*rect, radius, 1, edge);
        }
        if (focused)
            ui::StrokeRounded(*rect, radius, 2, theme.accentPale);
        return true;
    }
    return false;
}

[[nodiscard]] inline xodk::ui::Theme Make() {
    namespace ui = xodk::ui;
    ui::Theme theme = ui::PlainTheme();
    theme.accent = ui::MakeColour(LOGO_GREEN);
    theme.accentLight = ui::MakeColour(0x8BD97E);
    theme.accentPale = ui::MakeColour(0xD2F0CD);
    theme.accentDark = ui::MakeColour(0x2E6A22);
    theme.accentDeep = ui::MakeColour(0x0B0D10);
    theme.textOnAccent = ui::MakeColour(0x0B0D10);
    theme.text = ui::MakeColour(0xF5F5F5);
    theme.dimText = ui::MakeColour(0xA8B0B8);
    theme.warning = ui::MakeColour(0xF1B33C);
    theme.error = ui::MakeColour(0xFF6A5C);
    theme.metal = ui::MakeColour(0x6A727A);
    theme.panelTop = ui::MakeColour(PANEL_FILL);
    theme.panelBottom = ui::MakeColour(PANEL_FILL);
    theme.plateTop = ui::MakeColour(CONTROL_FILL);
    theme.plateBottom = ui::MakeColour(CONTROL_FILL);
    theme.track = ui::MakeColour(CONTROL_FILL);
    theme.headingPlate = ui::MakeColour(PANEL_FILL);
    theme.panelRadius = 8;
    theme.buttonRadius = 6;
    theme.glow = 0;
    theme.tabText = ui::MakeColour(0xC4CAC6);
    theme.selectedTabText = ui::MakeColour(0xF5F5F5);
    theme.capitals = true;
    theme.background = ui::Background::GRADIENT;
    theme.backgroundTop = ui::MakeColour(BACKGROUND_TOP);
    theme.backgroundBottom = ui::MakeColour(BACKGROUND_BOTTOM);
    theme.scanlines = false;
    theme.darkSides = false;
    theme.flatShading = true;
    theme.litLampRing = ui::MakeColour(LOGO_WHITE);
    theme.onLampFill = ui::MakeColour(LOGO_GREEN);
    theme.drawSurface = DrawFlatSurface;
    theme.stillSelection = true;
    theme.hideSelectionChevron = true;
    theme.hideMenuChevron = true;
    return theme;
}

// The glyph of a controller's button for a hint: XODK's, but A in the accent, as the controller's own bright green outshines the rest of the screen.
[[nodiscard]] inline xodk::ui::ButtonGlyph GamepadGlyph(xodk::input::gamepad::Button button)
{
    if (button == xodk::input::gamepad::Button::A)
        return xodk::ui::RoundGlyph("A", xodk::ui::MakeColour(LOGO_GREEN));
    return xodk::ui::GamepadGlyph(button);
}

// OXOS's font, Vegur (dot colon, CC0), regular and bold, from XODK's share/fonts (tools/xodk_app.mk names the folder to the compiler), built into
// each app that includes this header.
inline constexpr unsigned char FONT[] = {
#embed "vegur_regular.otf"
};
inline constexpr unsigned char BOLD_FONT[] = {
#embed "vegur_bold.otf"
};

// The font's sizes in canvas units: the widgets' text, and the menus' buttons and the dialogs' titles.
inline constexpr float TEXT_SIZE = 11;
inline constexpr float LARGE_TEXT_SIZE = 18;
inline constexpr float TITLE_TEXT_SIZE = 24;  // a screen's title, in bold
// Between letters, in canvas units: Vegur leaves no pixel between some pairs (F and T) at these sizes; a pixel at 480p and at 720p.
inline constexpr float LETTER_SPACING = 0.7f;

// The large size and the bold one once LoadFonts has loaded them.
inline std::optional<xodk::ui::Font> LoadedLargeFont;
inline std::optional<xodk::ui::Font> LoadedBoldFont;

// The font for a screen's own large text (a title, a count), drawn at scale 1: the large size, else the theme's font.
[[nodiscard]] inline xodk::ui::Font GetLargeFont()
{
    return LoadedLargeFont ? *LoadedLargeFont : xodk::ui::GetTheme().font;
}

// The font for a screen's title, bold at TITLE_TEXT_SIZE and drawn at scale 1: else the large font.
[[nodiscard]] inline xodk::ui::Font GetBoldFont()
{
    return LoadedBoldFont ? *LoadedBoldFont : GetLargeFont();
}

// Where the font's capitals sit in a line of text loaded at size: their top below the line's top, and their height, as parts of size.
inline constexpr float CAPITALS_TOP = 0.35f;
inline constexpr float CAPITALS_HEIGHT = 0.61f;

// The y to draw a line of capitals or digits at, in the font loaded at size, so that they are in the middle of a row from top, height tall.
[[nodiscard]] inline float CentreCapitals(float top, float height, float size)
{
    return top + (height - CAPITALS_HEIGHT * size) / 2 - CAPITALS_TOP * size;
}

// Loads OXOS's font at both sizes and sets the theme with them, each drawn at the size it was loaded at (a font drawn larger than that is soft).
// After xodk::ui::Open; without GPU memory for a size the theme keeps the built-in font there.
inline void LoadFonts()
{
    namespace ui = xodk::ui;
    namespace canvas = xodk::graphics::canvas;
    ui::Theme theme = ui::GetTheme();
    std::optional<ui::Font> text = canvas::LoadFont(FONT, sizeof FONT, TEXT_SIZE);
    if (!text)
        return;
    canvas::SetLetterSpacing(*text, LETTER_SPACING);
    theme.font = *text;
    theme.buttonTextScale = 1;
    if (std::optional<ui::Font> large = canvas::LoadFont(FONT, sizeof FONT, LARGE_TEXT_SIZE)) {
        canvas::SetLetterSpacing(*large, LETTER_SPACING);
        LoadedLargeFont = large;
        theme.ownMenuFont = true;
        theme.menuFont = *large;
        theme.menuTextScale = 1;
        theme.ownDialogTitleFont = true;
        theme.dialogTitleFont = *large;
        theme.dialogTitleScale = 1;
    }
    LoadedBoldFont = canvas::LoadFont(BOLD_FONT, sizeof BOLD_FONT, TITLE_TEXT_SIZE);
    if (LoadedBoldFont)
        canvas::SetLetterSpacing(*LoadedBoldFont, LETTER_SPACING);
    ui::SetTheme(theme);
}

} // namespace oxos_theme
