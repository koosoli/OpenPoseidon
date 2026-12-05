// SPDX-License-Identifier: GPL-3.0-or-later
// The radio in the speakers' own words, included by ConquestReferee.cpp inside its anonymous namespace (owner,
// 2026-11-02: "if an llm is selected in conquest mode ... not simply reading the script ... but saying it in its own
// words, so that it is not as repetitive"). With an LLM commanding either side, every spoken line -- a squad's report,
// its answer to an order, HQ's orders and pleas -- goes to that model to be reworded first, and is said when it comes
// back; the chat keeps the scripted line, the record of what happened. Without one, or when the model is busy, slow
// or changes a fact, the line is said as scripted (Llm::Reword, Llm::CleanWords).

// The model of the LLM commanding `side`, else of one commanding another side; false when none commands.
bool WordsModel(const Referee& r, int side, std::string& model)
{
    for (int pass = 0; pass < 2; pass++)
        for (int s = 0; s < r.war.sideCount && s < MaxSides; s++)
            if (r.options.llmCommander[s] && (pass == 1 || s == side))
            {
                model = r.options.llmModel[s];
                return true;
            }
    return false;
}

// A line on the player's radio, in the speaker's own words when an LLM commands (said once it answers).
bool SayRadio(const Referee& r, int side, const std::string& who, int voiceSeed, const std::string& text)
{
    std::string model;
    if (WordsModel(r, side, model) && Llm::Reword(who, voiceSeed, text, model))
        return true;
    return NpcChat::SayOnRadio(who, voiceSeed, text);
}

// Every frame, on the server and on a client alike: the lines the model has worded, said in the order they were asked
// for. Every line asked for is said here -- the model's words, or the script when it failed -- and every answer
// refused is logged with the reason, so the owner can see the model was asked (2026-11-02).
void StepWords()
{
    Llm::Words w;
    while (Llm::TakeWords(w))
    {
        if (!w.failure.empty() && !w.rateLimited)
            WarLog("the radio said a line as scripted (" + w.speaker + "): " + w.failure);
        NpcChat::SayOnRadio(w.speaker, w.voiceSeed, w.text);
    }
    if (const std::string note = Llm::TakeRateNote(); !note.empty())
        WarLog(note);
}
