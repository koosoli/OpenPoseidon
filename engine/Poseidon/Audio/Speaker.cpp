#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Audio/IAudioSystem.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Serialization/ParamArchive.hpp>
#include <Poseidon/Audio/Speaker.hpp>
#include <Poseidon/Audio/GameVoiceMute.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/World.hpp>
#include <Random/randomGen.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>

#include <Poseidon/UI/Locale/Languages.hpp>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Enums/EnumNames.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Memory/FastAlloc.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <cstdlib>
#include <map>
#include <set>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <string>
#include <Poseidon/Foundation/Time/Time.hpp>
#include <Poseidon/Foundation/Types/LLinks.hpp>

namespace Poseidon
{
using Poseidon::Foundation::EnumName;

static RStringB RandomMicOut()
{
    const ParamEntry& micOuts = Pars >> "CfgVoice" >> "micOuts";
    int i = toInt(GRandGen.RandomValue() * micOuts.GetSize());
    return micOuts[i];
}

BasicSpeaker::BasicSpeaker(const ParamEntry& cfg)
{
    const ParamEntry& dirs = cfg >> "directories";
    int n = dirs.GetSize();
    _directories.Realloc(n);
    _directories.Resize(n);
    for (int i = 0; i < n; i++)
    {
        RString dir = dirs[i];
        if (dir[0] == '\\')
        {
            _directories[i] = (const char*)dir + 1;
        }
        else
        {
            _directories[i] = RString("voice\\") + dir;
        }
    }
}

BasicSpeaker::BasicSpeaker(const ParamEntry& cwaFallback, const ParamEntry& a2Voice, const ParamEntry& a2Words)
    : BasicSpeaker(cwaFallback)
{
    _a2Words = &a2Words;
    const ParamEntry& dirs = a2Voice >> "directories";
    for (int i = 0; i < dirs.GetSize(); i++)
    {
        RString dir = dirs[i];
        _a2Directories.Add(dir.GetLength() > 0 && dir[0] == '\\' ? RString((const char*)dir + 1) : dir);
    }
}

static const char* const A2Silent = "*arma2-silent*";

// The clip the Arma 2 voice says `id` (a CWA radio word) with: the Arma 2 word that says the
// same (by the CWA word's file, else its name), one of its variants at random, under the
// voice's directory unless the variant is absolute; ".wss" or ".ogg" when it names none.
// Empty when Arma 2's radio has no such word or the voice has no clip for it.
RString BasicSpeaker::A2Clip(const RString& id) const
{
    if (!_a2Words || _a2Directories.Size() == 0)
        return RString();
    const ParamEntry* cwaWords = (Pars >> "CfgVoice").FindEntry("Words");
    const ParamEntry* cwaWord = cwaWords ? cwaWords->FindEntry(id) : nullptr;
    const char* a2 = nullptr;
    if (cwaWord && cwaWord->IsArray() && cwaWord->GetSize() > 0)
        a2 = Arma1Compat::Arma2RadioWord(RString((*cwaWord)[0].GetValue()));
    if (!a2)
        a2 = Arma1Compat::Arma2RadioWord(id);
    // Arrowhead's protocol renamed some words: "GetDownE" for "GetDown", "BoardThat",
    // "GetInThat", "TargetThat"; the word itself first, then those.
    const RString base0 = a2 ? RString(a2) : id;
    const ParamEntry* word = nullptr;
    for (const char* suffix : {"", "E", "That"})
    {
        word = _a2Words->FindEntry(base0 + RString(suffix));
        if (word && word->IsArray())
            break;
        word = nullptr;
    }
    if (word && word->GetSize() == 0)
        return RString(A2Silent); // Arma 2 says nothing for it ("Unknown[] = {}")
    if (!word)
    {
        static std::set<std::string> reported;
        if (reported.insert(std::string((const char*)id)).second)
            LOG_INFO(Audio, "Radio word '{}' has no word in the Arma 2 radio protocol: the CWA voice says it",
                     (const char*)id);
        return RString();
    }
    const int n = word->GetSize();
    const int pick = std::min(n - 1, toIntFloor(GRandGen.RandomValue() * n));
    for (int k = 0; k < n; k++)
    {
        RString v = (*word)[(pick + k) % n].GetValue();
        if (v.GetLength() == 0)
            continue;
        const RString base = v[0] == '\\' ? RString((const char*)v + 1) : _a2Directories[0] + v;
        const char* dot = strrchr((const char*)base, '.');
        const char* slash = strrchr((const char*)base, '\\');
        if (dot && (!slash || dot > slash))
        {
            if (QIFStreamB::FileExist(base))
                return base;
            continue;
        }
        for (const char* ext : {".wss", ".ogg", ".wav"})
            if (QIFStreamB::FileExist(base + RString(ext)))
                return base + RString(ext);
    }
    static std::set<std::string> missing;
    if (missing.insert(std::string((const char*)_a2Directories[0]) + "|" + (const char*)id).second)
        LOG_WARN(Audio, "Arma 2 voice {} has no clip for radio word '{}' ({}): the CWA voice says it",
                 (const char*)_a2Directories[0], (const char*)id, a2 ? a2 : (const char*)id);
    return RString();
}

// A word CfgVoice >> Words does not define (the bearing callouts' "at") still has a
// clip in the voice data when a speaker ships one under the word's own name
// (voice\Rob\at.wss). Use the speaker's own clip first, else the first speaker in
// CfgVoice >> voices that has it, so the word is spoken instead of left out.
static RString UndefinedWordClip(const RString& dir, const RString& id)
{
    const RString own = dir + id + RString(".wss");
    if (QIFStreamB::FileExist(own))
    {
        static std::set<std::string> ownLogged;
        if (ownLogged.insert((const char*)own).second)
            LOG_INFO(Audio, "Radio word '{}' is not in CfgVoice >> Words: spoken from {}", (const char*)id,
                     (const char*)own);
        return own;
    }
    static std::map<std::string, std::string> shared;
    const std::string key = (const char*)id;
    auto it = shared.find(key);
    if (it == shared.end())
    {
        std::string found;
        const ParamEntry& voice = Pars >> "CfgVoice";
        const ParamEntry* voices = voice.FindEntry("voices");
        for (int i = 0; voices && voices->IsArray() && i < voices->GetSize() && found.empty(); i++)
        {
            const ParamEntry* cls = voice.FindEntry(RString((*voices)[i].GetValue()));
            const ParamEntry* dirs = cls ? cls->FindEntry("directories") : nullptr;
            for (int d = 0; dirs && dirs->IsArray() && d < dirs->GetSize() && found.empty(); d++)
            {
                RString vdir = (*dirs)[d];
                RString full = vdir.GetLength() > 0 && vdir[0] == '\\' ? RString((const char*)vdir + 1)
                                                                       : RString("voice\\") + vdir;
                RString name = full + id + RString(".wss");
                if (QIFStreamB::FileExist(name))
                    found = (const char*)name;
            }
        }
        if (found.empty())
            LOG_WARN(Audio, "Radio word '{}' is not in CfgVoice >> Words and no speaker has a clip for it",
                     (const char*)id);
        else
            LOG_INFO(Audio, "Radio word '{}' is not in CfgVoice >> Words: speakers without their own clip use {}",
                     (const char*)id, found);
        it = shared.emplace(key, found).first;
    }
    return it->second.empty() ? RString() : RString(it->second.c_str());
}

IWave* BasicSpeaker::Say(RString id, float pitch, bool loop)
{
    RString dir = ENGINE_CONFIG.singleVoice ? _directories[1] : _directories[0];
    if (const RString a2 = A2Clip(id); a2.GetLength() > 0)
    {
        // a silent word is a 1 s pause. It must come from the sound scene (SayPause), which advances
        // its countdown every frame: a bare CreateEmptyWave is advanced by nobody, so it never ends,
        // and the radio channel saying it waited forever -- Showcase_Combined_Arms' squad stood still
        // until the radio watchdog released it (2026-11-25)
        if (strcmp(a2, A2Silent) == 0)
            return !GSoundsys ? nullptr : GSoundScene ? GSoundScene->SayPause(1) : GSoundsys->CreateEmptyWave(1);
        IWave* wave = GSoundScene->OpenAndPlayOnce2D(a2, 1, pitch, false);
        if (wave)
        {
            wave->SetKind(WaveSpeech);
            if (GameVoicesMuted())
                wave->SetVolume(0.0f);
            if (loop)
                wave->Repeat(1000);
        }
        return wave;
    }
    const ParamEntry* words = (Pars >> "CfgVoice").FindEntry("Words");
    const ParamEntry* wordEntry = words ? words->FindEntry(id) : nullptr;
    RString name;
    if (!wordEntry || !wordEntry->IsArray() || wordEntry->GetSize() == 0 ||
        RString((*wordEntry)[0].GetValue()).GetLength() == 0)
    {
        name = UndefinedWordClip(dir, id);
        if (name.GetLength() == 0)
        {
            // Nothing to play: name the word once; the radio carries on as before (the
            // failed wave still ends and passes the message on).
            static std::set<std::string> reported;
            if (reported.insert((const char*)id).second)
                LOG_WARN(Audio, "Radio word '{}' is not in CfgVoice >> Words", (const char*)id);
            name = dir + RString(".wss");
        }
    }
    else
    {
        const ParamEntry& word = Pars >> "CfgVoice" >> "Words" >> id;
        name = dir + word[0].GetValue() + RString(".wss");
    }

    IWave* wave = GSoundScene->OpenAndPlayOnce2D(name, 1, pitch, false);
    if (wave)
    {
        wave->SetKind(WaveSpeech);
        if (GameVoicesMuted())
            wave->SetVolume(0.0f); // still plays (the radio queue times on it), just silent
        if (loop)
        {
            wave->Repeat(1000);
        }
    }
    return wave;
}

RadioChannel::RadioChannel(ChatChannel chatChannel, NetworkObject* object, RadioNoise noise)
{
    _audible = false;
    _chatChannel = chatChannel;
    _object = object;
    _pauseAfter = 0;
    _pauseAfterMessage = 0;
    _noiseType = noise;
}

bool RadioChannel::Done() const
{
    if (_messageQueue.Size() > 0)
    {
        return false;
    }
    return _actualMsg == nullptr;
}

void RadioChannel::Simulate(float deltaT)
{
    if (_saying)
    {
        if (!_saying->IsTerminated())
        {
            // a radio sentence lasts seconds; one whose wave has not ended after 30 s never will.
            // Showcase_Combined_Arms' squad channel held one for minutes, and a group waits for its
            // channel before it completes a waypoint, so the squad never went on to the extraction
            // (2026-11-24). Release it as if it had been heard. OP_RADIO_WATCHDOG=0: wait forever.
            static const bool watchdog = [] {
                const char* v = std::getenv("OP_RADIO_WATCHDOG");
                return !(v && v[0] == '0');
            }();
            // a head wave that was stopped without ending (state StoppedReplayable) never starts again by
            // itself: every one of the stuck waves seen in Showcase_Combined_Arms was such an empty, muted
            // wave, six in eight minutes -- so it waits 2 s, not 30
            const float limit = _saying->State() == WaveState::StoppedReplayable ? 2.0f : 30.0f;
            if (!watchdog || Glob.time.toFloat() - _sayingSince < limit)
            {
                return;
            }
            static int reported = 0;
            if (reported++ < 20)
            {
                LOG_WARN(Audio,
                         "Radio: wave '{}' did not end in {:.0f} s (state {}, offset {:.2f} of {:.2f} s, muted {}, "
                         "volume {:.2f}, message {}) -- released",
                         _saying->NameCStr(), Glob.time.toFloat() - _sayingSince, (int)_saying->State(),
                         _saying->GetCurrentOffsetSeconds(), _saying->GetLength(), _saying->IsMuted(),
                         _saying->GetVolume(), _actualMsg ? _actualMsg->GetPriorityClass() : "-");
            }
            _saying->Stop();
        }
        // release wave
        _saying.Free();
        // stop noise channel
        if (_speaker.IsSpeakerValid() && _noiseType == RNRadio)
        {
            _noise = _speaker.SayNoPitch(RandomMicOut(), false);
        }
        else
        {
            _noise.Free();
        }
        // noise will auto-terminated
    }
    // here _noise must contain _micOut (non-looped)
    if (_noise)
    {
        if (!_noise->IsTerminated())
        {
            return;
        }
        _noise.Free();
        // give other channels an opportunity to start
        // (they may contain higher priority messages)
        return;
    }

    _pauseAfterMessage -= deltaT;
    if (_pauseAfterMessage <= 0)
    {
        NextMessage();
    }
}

struct ForceTrasmitContext : public RefCount
{
    Link<RadioMessage> _message;

  public:
    ForceTrasmitContext(RadioMessage* msg) : _message(msg) {}

    USE_FAST_ALLOCATOR
};

DEFINE_FAST_ALLOCATOR(ForceTrasmitContext)

void ForceTransmit(IWave* wave, RefCount* context)
{
    if (context)
    {
        RadioMessage* msg = static_cast<ForceTrasmitContext*>(context)->_message;
        if (msg && !msg->IsTransmitted())
        {
            msg->Transmitted();
            msg->SetTransmitted();
        }
    }
}

void RadioChannel::Say(Speaker* speaker, RString id, float pauseAfter, bool transmit)
{
    if (!speaker)
    {
        return;
    }

    if (!_saying)
    {
        // start queue
        _speaker = *speaker;
        _saying = speaker->Say(id);
        _sayingSince = Glob.time.toFloat();
        if (_saying)
        {
            if (transmit)
            {
                _saying->SetOnPlay(ForceTransmit, new ForceTrasmitContext(_actualMsg));
            }
            _saying->Play(); // start playback (once)
            //  start noise
            if (_noiseType == RNRadio)
            {
                _noise = speaker->SayNoPitch("loop", true);
            }
        }
    }
    else
    {
        IWave* wave = speaker->Say(id);
        if (wave)
        {
            if (transmit)
            {
                wave->SetOnPlay(ForceTransmit, new ForceTrasmitContext(_actualMsg));
            }
            wave->Queue(_saying);
        }
    }
    if (pauseAfter > 0.01)
    {
        IWave* wave = GSoundScene->SayPause(pauseAfter);
        if (wave)
        {
            wave->Queue(_saying);
        }
    }
}

void RadioChannel::Transmit(RadioMessage* msg, int language)
{
    // add single message to message queue
    msg->SetLanguage(language);

    const ParamEntry& cls = Res >> "RadioProtocol" >> msg->GetPriorityClass();
    int priority = cls >> "priority";
    float timeout = cls >> "timeout";
    msg->SetPriority(priority);
    msg->SetTimeOut(Glob.time + timeout);

    int n = _messageQueue.Size();
    for (int i = 0; i < n; i++)
    {
        if (priority > _messageQueue[i]->GetPriority())
        {
            _messageQueue.Insert(i, msg);
            return;
        }
    }
    _messageQueue.Add(msg);
}

void RadioChannel::Cancel(RadioMessage* msg)
{
    // remove from queue/current message
    if (msg == _actualMsg)
    {
        msg->Canceled();
        _actualMsg.Free();
        NextMessage();
        return;
    }
    for (int i = 0; i < _messageQueue.Size(); i++)
    {
        if (_messageQueue[i] == msg)
        {
            msg->Canceled();
            _messageQueue.Delete(i);
            return;
        }
    }
    Fail("Canceled message never transmitted.");
}

void RadioChannel::CancelAllMessages()
{
    for (int i = 0; i < _messageQueue.Size(); i++)
    {
        _messageQueue[i]->Canceled();
    }
    _messageQueue.Resize(0);
    if (_actualMsg)
    {
        _actualMsg->Canceled();
    }
    _actualMsg.Free();
    NextMessage();
}

void RadioChannel::Replace(RadioMessage* msg, RadioMessage* with)
{
    // replace in queue/current message
    if (msg == _actualMsg)
    {
        // do not change words of actual message, only text displayed
        _actualMsg->Canceled();
        _actualMsg = with;
        return;
    }
    for (int i = 0; i < _messageQueue.Size(); i++)
    {
        if (_messageQueue[i] == msg)
        {
            _messageQueue[i] = with;
            return;
        }
    }
    Fail("Replaced message never transmitted.");
}

void RadioChannel::SetAudible(bool audible)
{
    if (_audible && !audible)
    {
        if (_actualMsg)
        {
            _actualMsg->Transmitted(); // confirm xmit done
            _actualMsg = nullptr;
            _pauseAfterMessage = 0;
            _pauseAfter = 0;
        }
    }
    _audible = audible;
}

template <>
const EnumName* Poseidon::Foundation::GetEnumNames(RadioNoise dummy)
{
    static const EnumName RadioNoiseNames[] = {EnumName(RNRadio, "RADIO"), EnumName(RNIntercomm, "ICOM"),
                                               EnumName(RNNone, "NONE"), EnumName()};
    return RadioNoiseNames;
}

LSError RadioChannel::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(ar.Serialize("audible", _audible, 1))
    PARAM_CHECK(ar.Serialize("chatChannel", (int&)_chatChannel, 1))
    PARAM_CHECK(ar.Serialize("actualMsg", _actualMsg, 1))
    PARAM_CHECK(ar.Serialize("messageQueue", _messageQueue, 1))
    PARAM_CHECK(ar.SerializeEnum("noiseType", _noiseType, 1, RNRadio))
    return LSOK;
}

bool RadioChannel::IsSilent() const
{
    if (!IsEmpty())
    {
        return false;
    }
    return !_saying && !_noise;
}

RadioMessage* RadioChannel::GetNextMessage(int& index) const
{
    index++;
    if (index < 0)
    {
        index = 0;
    }

    for (; index < _messageQueue.Size(); index++)
    {
        RadioMessage* msg = _messageQueue[index];
        if (msg)
        {
            return msg;
        }
    }
    return nullptr;
}

RadioMessage* RadioChannel::GetPrevMessage(int& index) const
{
    index--;
    int n = _messageQueue.Size();
    if (index >= n)
    {
        index = n - 1;
    }
    for (; index >= 0; index--)
    {
        RadioMessage* msg = _messageQueue[index];
        if (msg)
        {
            return msg;
        }
    }
    return nullptr;
}

RadioMessage* RadioChannel::FindNextMessage(int type, int& index) const
{
    index++;
    if (index < 0)
    {
        index = 0;
    }
    for (; index < _messageQueue.Size(); index++)
    {
        RadioMessage* msg = _messageQueue[index];
        if (!msg)
        {
            continue;
        }
        if (msg->GetType() == type)
        {
            return msg;
        }
    }
    return nullptr;
}

RadioMessage* RadioChannel::FindPrevMessage(int type, int& index) const
{
    index--;
    int n = _messageQueue.Size();
    if (index >= n)
    {
        index = n - 1;
    }
    for (; index >= 0; index--)
    {
        RadioMessage* msg = _messageQueue[index];
        if (!msg)
        {
            continue;
        }
        if (msg->GetType() == type)
        {
            return msg;
        }
    }
    return nullptr;
}

} // namespace Poseidon
