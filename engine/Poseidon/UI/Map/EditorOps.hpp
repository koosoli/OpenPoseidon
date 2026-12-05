#pragma once
// Mission editor operations on the arcade template, apart from the screen that calls them:
//  * a fingerprint of a template and an undo / redo history built on it,
//  * composition templates: the selection (units, vehicles, their routes, triggers, markers and
//    synchronisations) saved as a file in the profile (<user>\EditorTemplates\*.optpl - a
//    "Mission" class exactly as in mission.sqm plus a few tpl* keys), listed, loaded and placed,
//  * the stock clipboard kept in the profile, so a copy survives into another mission,
//  * the mission check (errors and warnings, each with a place on the map when it has one).
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later, as this project):
// engine/Poseidon/Game/Vbs1/EditorOps.{hpp,cpp} and the undo history of Game/Vbs1/EditorUi.cpp.
// See THIRD_PARTY_NOTICES.md.

#include <Poseidon/AI/ArcadeTemplate.hpp>

#include <string>
#include <vector>

namespace Poseidon::EditorOps
{
//! a hash of everything the template saves (the selection is not saved, so it is not included)
unsigned long long Fingerprint(const ArcadeTemplate& t);

//! Undo / redo by whole-template snapshots. Commit() is cheap to call often: it only records a
//! step when the fingerprint changed since the last commit.
class UndoHistory
{
  public:
    static constexpr size_t MaxSteps = 60;

    //! forgets the history; `t` becomes the committed state
    void Reset(const ArcadeTemplate& t, const void* owner = nullptr);
    //! records `t` as a new step if it differs from the committed state; true if it did
    bool Commit(const ArcadeTemplate& t);
    //! commits `t`, then replaces it with the previous (next) state; false if there is none
    bool Undo(ArcadeTemplate& t);
    bool Redo(ArcadeTemplate& t);

    bool CanUndo() const { return !_undo.empty(); }
    bool CanRedo() const { return !_redo.empty(); }
    size_t UndoSteps() const { return _undo.size(); }
    size_t RedoSteps() const { return _redo.size(); }
    //! the template the history belongs to (the editor switches mission / intro / outros)
    const void* Owner() const { return _owner; }

  private:
    bool Step(ArcadeTemplate& t, std::vector<ArcadeTemplate>& from, std::vector<ArcadeTemplate>& to);

    std::vector<ArcadeTemplate> _undo, _redo;
    ArcadeTemplate _committed;
    unsigned long long _hash = 0;
    const void* _owner = nullptr;
    bool _valid = false;
};

//! the selected part of a template, with the selected groups' routes, their triggers and markers;
//! false if nothing is selected
bool ExtractSelection(ArcadeTemplate& src, ArcadeTemplate& out);

struct Summary
{
    int men = 0, vehicles = 0, groups = 0, waypoints = 0, triggers = 0, markers = 0;
    int side = -1; // the side most units are on (TargetSide), -1 none
};
Summary Summarize(const ArcadeTemplate& t);
//! "4 men, 1 vehicle, 3 waypoints"
std::string SummaryText(const Summary& s);

struct TemplateInfo
{
    std::string file;
    std::string name, description, created, world;
    int side = -1;
    Summary sum;
};
//! <user>\EditorTemplates\ (with the trailing separator)
std::string TemplatesDir();
//! the templates in `dir` (TemplatesDir() when empty), newest first; the fork's *.vbs1rtpl too
std::vector<TemplateInfo> ListTemplates(const std::string& dir = std::string());
//! writes `t` as a template file; `path` empty: a new file in TemplatesDir(). Returns the path, "" on failure
std::string SaveTemplate(ArcadeTemplate& t, const std::string& name, const std::string& description,
                         const std::string& path = std::string());
bool LoadTemplate(const std::string& file, ArcadeTemplate& out);
bool DeleteTemplate(const std::string& file);

//! merges `tpl` into `dst`: centred on `pos`, turned by `rotRad`, set on the ground (when a
//! landscape is loaded); the placed items end up selected (dst's selection is cleared first)
//! `side` >= 0 moves every group onto that side (soldiers' and common vehicles' classes follow it,
//! ClassForSide), `spread` > 0 moves each group by up to that many metres at random
void Place(ArcadeTemplate& dst, ArcadeTemplate tpl, Vector3Par pos, float rotRad, int side = -1, float spread = 0);

//! the class a unit of `cls` would have on `side` (SoldierWB -> SoldierEB...), `cls` if there is none
std::string ClassForSide(const std::string& cls, int side);

// the stock clipboard (GetGClipboard) kept in the profile between sessions and missions
void SaveClipboard();
//! true if the clipboard was empty and was read from the profile
bool LoadClipboardIfEmpty();

struct Issue
{
    int severity = 1; // 2 error, 1 warning
    std::string text;
    Vector3 pos = VZero;
    bool hasPos = false;
};
//! the mission check, errors first
void CheckMission(ArcadeTemplate& t, bool multiplayer, std::vector<Issue>& out);
int CountErrors(const std::vector<Issue>& issues);
} // namespace Poseidon::EditorOps
