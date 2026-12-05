// EditorStyle: which mission editor is in force (Vanilla options, MrDudeX 2026-12-01). Classic, the
// stock editor, is the default; POSEIDON_EDITOR overrides the game.cfg setting; a setting changed
// while an editor is open waits for the next editor session.

#include <Poseidon/UI/Editor/EditorStyle.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

using namespace Poseidon;

TEST_CASE("EditorStyle: the environment overrides the setting, Classic by default", "[UI][EditorStyle]")
{
    // no environment value: the setting, out-of-range values fall back to Classic
    CHECK(EditorStyle::Resolve(nullptr, EditorStyle::kClassic) == EditorStyle::kClassic);
    CHECK(EditorStyle::Resolve(nullptr, EditorStyle::kExtended) == EditorStyle::kExtended);
    CHECK(EditorStyle::Resolve("", EditorStyle::kExtended) == EditorStyle::kExtended);
    CHECK(EditorStyle::Resolve(nullptr, 5) == EditorStyle::kClassic);
    CHECK(EditorStyle::Resolve(nullptr, -1) == EditorStyle::kClassic);

    // POSEIDON_EDITOR=classic (any case) forces Classic, any other value Extended (as before)
    CHECK(EditorStyle::Resolve("classic", EditorStyle::kExtended) == EditorStyle::kClassic);
    CHECK(EditorStyle::Resolve("Classic", EditorStyle::kExtended) == EditorStyle::kClassic);
    CHECK(EditorStyle::Resolve("vbs", EditorStyle::kClassic) == EditorStyle::kExtended);
    CHECK(EditorStyle::Resolve("extended", EditorStyle::kClassic) == EditorStyle::kExtended);
    CHECK(EditorStyle::Resolve("1", EditorStyle::kClassic) == EditorStyle::kExtended);
}

TEST_CASE("EditorStyle: a change applies at the next editor session", "[UI][EditorStyle]")
{
    const int before = EditorStyle::Setting();

    EditorStyle::SetSetting(EditorStyle::kClassic);
    EditorStyle::BeginEditorSession();
    CHECK(EditorStyle::Resolve(nullptr, EditorStyle::Setting()) == EditorStyle::kClassic);

    // changed while that editor is open (Options from the preview's pause menu)
    EditorStyle::SetSetting(EditorStyle::kExtended);
    CHECK(EditorStyle::Setting() == EditorStyle::kExtended);
    if (!std::getenv("POSEIDON_EDITOR")) // only without an override in the test shell
        CHECK(EditorStyle::Current() == EditorStyle::kClassic);

    // the next editor takes it
    EditorStyle::BeginEditorSession();
    if (!std::getenv("POSEIDON_EDITOR"))
        CHECK(EditorStyle::Current() == EditorStyle::kExtended);

    EditorStyle::SetSetting(EditorStyle::kClassic + 7); // out of range
    CHECK(EditorStyle::Setting() == EditorStyle::kClassic);

    EditorStyle::SetSetting(before);
    EditorStyle::BeginEditorSession();
}
