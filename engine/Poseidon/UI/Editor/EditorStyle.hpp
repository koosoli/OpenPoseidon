#pragma once
// Which mission editor the player sees (Vanilla options, MrDudeX 2026-12-01):
//   Classic  - the stock Cold War Assault editor: stock screen, stock dialogs, stock map icons, no
//              mission check before Save / Preview. THE DEFAULT (owner MrDudeX, 2026-12-01).
//   Extended - the VBS1 Remastered editor: the editor screen (EditorScreen, b3b549ec), the editor
//              windows (EditorWindows, UnitWindow), NATO tactical symbols (c16c77efd) and the
//              mission check before Save / Preview (970e81c04).
// The keyboard extras of the stock editor (Ctrl+Z / Ctrl+Y, Ctrl+C / Ctrl+V, Ctrl+T, Ctrl+K, F10,
// Ctrl+M symbols) stay in both: they change nothing on screen until used.
//
// Chosen in Options > Game > Classic / Vanilla, stored in game.cfg "editorStyle" (0 / 1).
// POSEIDON_EDITOR overrides it for harnesses and shells: "classic" = Classic, any other non-empty
// value (vbs, extended, new, 1) = Extended.
//
// The style is fixed for one editor session: a change made while an editor is open (Options from
// the preview's pause menu) applies the next time the editor opens.

namespace Poseidon::EditorStyle
{
enum Style : int
{
    kClassic = 0,
    kExtended = 1,
};

//! pure resolution, unit-tested: the environment value (may be null) over the stored setting
int Resolve(const char* env, int setting);

//! the stored setting (game.cfg / the options page), without the environment override
int Setting();
//! sets the stored setting (out-of-range values fall back to Classic); applies at the next editor open
void SetSetting(int style);

//! called when the editor opens: takes the current setting for this editor session
void BeginEditorSession();

//! the style in force now (environment override, else this editor session's style)
int Current();
inline bool Extended()
{
    return Current() == kExtended;
}
} // namespace Poseidon::EditorStyle
