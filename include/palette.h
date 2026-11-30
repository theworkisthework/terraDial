#pragma once
#include <lvgl.h>
#include <stdint.h>

// Three themes, picked in Settings > Display:
//
// Dark and Light are terraForge's two themes, ported 1:1 from that
// project's design tokens (theworkisthework/terraForge,
// src/renderer/src/index.css -- the `:root` block is dark/default;
// `:root.light` is the light theme). Values are copied exactly rather than
// re-derived so the plotter's desk panel and its desktop app read as one
// product: deep navy/sea-blue surfaces with a single hot red-magenta
// accent.
//
// terraPen follows the terraPen brand (the playbook in terrapen_identity/
// terraPen_brandPlaybook.pdf, as terrapen.uk wears it): near-black surfaces
// with white copy, lime as the accent, and coral for text and icons on
// lime, icons at rest and secondary accents -- the website's lime header
// with coral links, on its black page. Coral is also the alert, so E-Stop
// still reads as a warning.
//
// This replaced the earlier "TerraPen Dial UI" mockup skin (a muted
// graphite-lavender scheme). The layout still follows that mockup -- only
// the colours changed.
//
// Exact fidelity depends on the real IPS panel, not a monitor -- nudge
// these after flashing if something looks off, rather than treating the hex
// values as gospel.
namespace Palette
{
    // Picked once at boot from Config::get().theme (applied in setup()).
    // The UI builds its styles from these functions as it is created, so
    // changing theme takes effect on the next boot -- the setting reboots
    // the panel.
    enum class Theme : uint8_t { Dark = 0, Light = 1, TerraPen = 2 };
    inline Theme &themeRef() { static Theme t = Theme::Dark; return t; }
    inline Theme theme() { return themeRef(); }
    inline void setTheme(Theme t) { themeRef() = t; }
    inline bool isLight() { return theme() == Theme::Light; }

    // Dark's value, Light's, then terraPen's.
    inline lv_color_t pick(uint32_t dark, uint32_t light, uint32_t pen)
    {
        switch (theme())
        {
            case Theme::Light: return lv_color_hex(light);
            case Theme::TerraPen: return lv_color_hex(pen);
            default: return lv_color_hex(dark);
        }
    }

    // -- Surfaces, darkest to lightest --
    inline lv_color_t bgTerminal() { return pick(0x0d1117, 0xf6f8fa, 0x0b0b0b); }  // --tf-bg-terminal, deepest (log/console style panes)
    inline lv_color_t bgApp() { return pick(0x1a1a2e, 0xc9d1e6, 0x121212); }       // --tf-bg-app, the screen background
    inline lv_color_t bgPanel() { return pick(0x16213e, 0xffffff, 0x1a1a1a); }     // --tf-bg-panel
    inline lv_color_t bgSecondary() { return pick(0x0f3460, 0xdde4f5, 0x262626); } // --tf-bg-secondary, the "dark sea blue" raised surface: cards, chips, buttons
    inline lv_color_t bgSecondaryHover() { return pick(0x1a4a8a, 0xc5d0ec, 0x303030); } // --tf-bg-secondary-hover

    // -- Lines and text --
    inline lv_color_t border() { return pick(0x5c7a9e, 0x7584a8, 0x4a4a4a); }    // --tf-border
    inline lv_color_t text() { return pick(0xe0e0e0, 0x1a1e2e, 0xf5f5f5); }      // --tf-text (slightly off pure white)
    inline lv_color_t textMuted() { return pick(0x9ca3af, 0x5a6080, 0xb3b3b3); } // --tf-text-muted
    inline lv_color_t textFaint() { return pick(0x818ea5, 0x5d6e88, 0x8c8c8c); } // --tf-text-faint

    // -- Accents --
    // The red-magenta that defines terraForge's look against the navy;
    // terraPen's lime.
    inline lv_color_t accent() { return pick(0xe94560, 0xb82d45, 0xe5f15c); }      // --tf-accent
    inline lv_color_t accentHover() { return pick(0xc73d56, 0x9a2539, 0xcbd64a); } // --tf-accent-hover
    // Foreground for text/icons on accent() fills. terraForge's accent is a
    // saturated mid-tone red, so it needs light text on top; terraPen's
    // lime takes coral, as the website's header does.
    inline lv_color_t accentFg() { return pick(0xffffff, 0xffffff, 0xe83b68); }
    // Informational secondary accent -- terraForge's file-browser blue.
    // Used where something needs to stand out WITHOUT competing with the
    // red (e.g. the "pen down" status pill). terraPen spends it on coral,
    // its second brand colour: section titles, the demo tag, the
    // spirograph's gear.
    inline lv_color_t accentSecondary() { return pick(0x60a0ff, 0x1d4ed8, 0xe83b68); } // --tf-fs-blue-text

    // Icons at rest (unselected ring items, back arrows, screen headers).
    // terraForge keeps them muted grey; terraPen colours them coral.
    inline lv_color_t icon() { return pick(0x9ca3af, 0x5a6080, 0xe83b68); }
    // Status that's information, not a call to act: homing, a light rail
    // that's reachable. terraForge's blue; terraPen's teal.
    inline lv_color_t info() { return pick(0x60a0ff, 0x1d4ed8, 0x66cccc); }
    // The machine in ALARM. terraForge's red accent; in terraPen the accent
    // is lime, which says nothing like "alarm", so coral.
    inline lv_color_t alarmState() { return pick(0xe94560, 0xb82d45, 0xe83b68); }

    inline lv_color_t selectedFill() { return pick(0x1a3a6e, 0xbfcff0, 0x2c2f16); } // --tf-file-selected, dim blue selected-row fill

    // Run / Done green and Hold amber: literal on CNC gear in any theme,
    // but the bright dark-theme values wash out on a light background.
    inline lv_color_t ok() { return pick(0x3ddc84, 0x1e8e4e, 0x3ddc84); }
    inline lv_color_t warn() { return pick(0xffa726, 0xb86e00, 0xffa726); }

    // Deliberately a deeper, heavier red than accent(): E-Stop has to read
    // as an escalation, and the accent alone is too common elsewhere in the
    // UI (selected dial item, active chips) to carry that weight by itself.
    inline lv_color_t alert() { return pick(0xd12b3f, 0xa8202f, 0xe83b68); }
    // Text and icons on alert() fills. White in every theme: terraPen's
    // accentFg() is coral itself, to sit on lime.
    inline lv_color_t alertFg() { return lv_color_hex(0xffffff); }
}
