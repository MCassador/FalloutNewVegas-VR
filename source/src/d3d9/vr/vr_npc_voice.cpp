#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <iterator>
#include <unordered_map>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_npc_touch.h"
#include "vr_npc_voice.h"

// 26/11: port of upstream v0.11's VrNpcReaction (2a9418bfa, e40b0ee75, 793f94841, 9be47fe1c), the voice only, see the header.
// Every function is checked through a call of the game's own (call site -> function), and those 14 calls were checked in the
// running game's decrypted image (fnv-re\FalloutNV.mem); fCommentOnPlayerActionsTimer at 0x011D0174 holds 60.0 there.

namespace dxvk {

  namespace {

    constexpr uintptr_t TopicGetTopicCallSite            = 0x00978137;
    constexpr uintptr_t TopicGetTopic                    = 0x0061A2D0;
    constexpr uintptr_t ActorStartGreetingPlayerCallSite = 0x00978149;
    constexpr uintptr_t ActorStartGreetingPlayer         = 0x008BC3D0;
    constexpr uintptr_t ActorCanSpeakCallSite            = 0x00977D4B;
    constexpr uintptr_t ActorCanSpeak                    = 0x00884480;
    constexpr uintptr_t ActorIsTalkingCallSite           = 0x00977DCA;
    constexpr uintptr_t ActorIsTalking                   = 0x008A67F0;
    constexpr uintptr_t ActorIsInCombatCallSite          = 0x00977D73;
    constexpr uintptr_t ActorIsInCombat                  = 0x00493BB0;
    constexpr uintptr_t ActorSkipsBehaviorCallSite       = 0x00977D84;
    constexpr uintptr_t ActorSkipsBehavior               = 0x008A78F0;
    constexpr uintptr_t ActorIsPlayerTeammateCallSite    = 0x00977D93;
    constexpr uintptr_t ActorIsPlayerTeammate            = 0x00566950;
    constexpr uintptr_t TopicGetMatchingInfoCallSite     = 0x008D60A7;
    constexpr uintptr_t TopicGetMatchingInfo             = 0x0061A720;
    constexpr uintptr_t TopicInfoLoadResponsesCallSite   = 0x0083C5C0;
    constexpr uintptr_t TopicInfoLoadResponses           = 0x0061E760;
    constexpr uintptr_t ResponseListDestroyCallSite      = 0x0083C645;
    constexpr uintptr_t ResponseListDestroy              = 0x0061F440;
    constexpr uintptr_t ResponseGetAudioFullPathCallSite = 0x0083D35F;
    constexpr uintptr_t ResponseGetAudioFullPath         = 0x00616F40;
    constexpr uintptr_t BSStringConstructCallSite        = 0x0083D2D3;
    constexpr uintptr_t BSStringConstruct                = 0x004037B0;
    constexpr uintptr_t BSStringDestroyCallSite          = 0x0083D3B1;
    constexpr uintptr_t BSStringDestroy                  = 0x004037D0;
    constexpr uintptr_t FileFinderLocateCallSite         = 0x004D530B;
    constexpr uintptr_t FileFinderLocate                 = 0x00456A20;
    constexpr uintptr_t ProcessListsSingleton            = 0x011E0E80;
    constexpr uintptr_t ProcessListsCommentTimer         = 0x154;
    constexpr uintptr_t CommentOnPlayerActionsTimerSetting = 0x011D0174;
    constexpr uintptr_t SettingValue                     = 0x4;
    constexpr uint32_t  SitSleepSleeping                 = 9;
    constexpr uint32_t  BehaviorReactToPlayerActions     = 4;
    constexpr uint32_t  DialogueTypeTopic                = 0;
    constexpr uint32_t  TopicPlayerAiming                = 8;
    constexpr uint32_t  TopicPlayerFiring                = 3;
    constexpr uintptr_t PlayerLastHelloTime              = 0xE24;
    constexpr uintptr_t TopicInfoQuest                   = 0x48;
    constexpr size_t    BSStringSize                     = 8;

    using ActorTestFn     = bool (__fastcall*)(uint8_t* actor, void* unused);
    using SkipsBehaviorFn = bool (__fastcall*)(uint8_t* actor, void* unused, uint32_t behavior);
    using IsDeadFn        = uint32_t (__fastcall*)(uint8_t* actor, void* unused, uint32_t unknown);
    using SitStateFn      = uint32_t (__fastcall*)(uint8_t* actor, void* unused);
    using GetTopicFn      = void* (__cdecl*)(uint32_t type, uint32_t index);
    using GreetFn         = void (__fastcall*)(uint8_t* actor, void* unused, void* topic);
    using MatchingInfoFn  = uint8_t* (__fastcall*)(void* topic, void* unused, uint8_t* speaker, uint8_t* target);
    using LoadResponsesFn = void* (__fastcall*)(uint8_t* info, void* unused, void** wrapper);
    using DestroyListFn   = void (__fastcall*)(void** wrapper, void* unused);
    using AudioPathFn     = bool (__fastcall*)(void* response, void* unused, uint8_t* speaker, void* quest,
                                               void* topic, uint8_t* info, void* path);
    using StringFn        = void (__fastcall*)(void* string, void* unused);
    using LocateFn        = int32_t (__cdecl*)(const char* name, char* path, uint32_t skip, int32_t archive);

    struct Topic {
      uint32_t    index;
      const char* name;
    };

    constexpr Topic Topics[] = {
      { TopicPlayerAiming, "a weapon aimed at it" },
      { TopicPlayerFiring, "a shot fired near it" },
    };

    // The game picks at random among the actor's lines, some with no audio for its voice
    constexpr uint32_t VoicedLineTries = 8;
    constexpr uint32_t MaxLogs         = 80;

    bool      g_enabled   = true;
    bool      g_checked   = false;
    bool      g_found     = false;
    uint32_t  g_nextTopic = 0;
    uint32_t  g_logs      = 0;
    uint32_t  g_complainer = 0;
    uintptr_t g_heldBefore[2] = { };
    std::unordered_map<uint32_t, double> g_silentUntil;
    const auto g_start = std::chrono::steady_clock::now();

    template<typename T>
    T field(const uint8_t* base, uintptr_t offset) {
      T value;
      std::memcpy(&value, base + offset, sizeof(value));
      return value;
    }

    template<typename Fn>
    Fn slot(const void* object, uintptr_t at) {
      return reinterpret_cast<Fn>((*reinterpret_cast<const uintptr_t* const*>(object))[at / sizeof(uintptr_t)]);
    }

    double now() {
      return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    }

    std::string hexId(uint32_t id) {
      char text[16];
      std::snprintf(text, sizeof(text), "%08X", id);
      return text;
    }

    bool test(uintptr_t function, uint8_t* actor) {
      return reinterpret_cast<ActorTestFn>(function)(actor, nullptr);
    }

    float* commentTimer() {
      return reinterpret_cast<float*>(ProcessListsSingleton + ProcessListsCommentTimer);
    }

    float commentInterval() {
      float v = *reinterpret_cast<const float*>(CommentOnPlayerActionsTimerSetting + SettingValue);
      return v > 0.0f && v < 600.0f ? v : 10.0f;
    }

    bool found() {
      if (g_checked)
        return g_found;

      g_checked = true;
      g_found = VrGameMemory::callsTo(TopicGetTopicCallSite, TopicGetTopic)
        && VrGameMemory::callsTo(ActorStartGreetingPlayerCallSite, ActorStartGreetingPlayer)
        && VrGameMemory::callsTo(ActorCanSpeakCallSite, ActorCanSpeak)
        && VrGameMemory::callsTo(ActorIsTalkingCallSite, ActorIsTalking)
        && VrGameMemory::callsTo(ActorIsInCombatCallSite, ActorIsInCombat)
        && VrGameMemory::callsTo(ActorSkipsBehaviorCallSite, ActorSkipsBehavior)
        && VrGameMemory::callsTo(ActorIsPlayerTeammateCallSite, ActorIsPlayerTeammate)
        && VrGameMemory::callsTo(TopicGetMatchingInfoCallSite, TopicGetMatchingInfo)
        && VrGameMemory::callsTo(TopicInfoLoadResponsesCallSite, TopicInfoLoadResponses)
        && VrGameMemory::callsTo(ResponseListDestroyCallSite, ResponseListDestroy)
        && VrGameMemory::callsTo(ResponseGetAudioFullPathCallSite, ResponseGetAudioFullPath)
        && VrGameMemory::callsTo(BSStringConstructCallSite, BSStringConstruct)
        && VrGameMemory::callsTo(BSStringDestroyCallSite, BSStringDestroy)
        && VrGameMemory::callsTo(FileFinderLocateCallSite, FileFinderLocate)
        && VrGameMemory::readable(ProcessListsSingleton + ProcessListsCommentTimer, sizeof(float))
        && VrGameMemory::readable(CommentOnPlayerActionsTimerSetting, 2 * sizeof(float));

      Logger::info(g_found
        ? str::format("VR: Held NPC voice (d3d9.vrHeldNpcSpeaks): an NPC the hand holds says its line for a weapon aimed at it or a shot "
            "fired near it, as it is taken and again while held, at most once every ", commentInterval(), " s each (no crime, no attack)")
        : std::string("VR: Held NPC voice: the game's comment functions were not found (another executable or a plugin's hook), the held stay silent"));
      return g_found;
    }

    bool canComment(uint8_t* actor) {
      bool dead     = slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF;
      bool asleep   = slot<SitStateFn>(actor, VrGame::GetSitStateSlot)(actor, nullptr) == SitSleepSleeping;
      bool teammate = test(ActorIsPlayerTeammate, actor);
      bool skips    = reinterpret_cast<SkipsBehaviorFn>(ActorSkipsBehavior)(actor, nullptr, BehaviorReactToPlayerActions);
      return !dead && !asleep && !test(ActorIsInCombat, actor) && test(ActorCanSpeak, actor) && (!skips || teammate);
    }

    bool isVoiced(uint8_t* actor, void* topic, uint8_t* info) {
      void* responses = nullptr;
      reinterpret_cast<LoadResponsesFn>(TopicInfoLoadResponses)(info, nullptr, &responses);
      bool voiced = false;

      if (responses) {
        alignas(4) uint8_t path[BSStringSize];
        reinterpret_cast<StringFn>(BSStringConstruct)(path, nullptr);
        reinterpret_cast<AudioPathFn>(ResponseGetAudioFullPath)(responses, nullptr, actor, field<void*>(info, TopicInfoQuest), topic, info, path);
        const char* name = field<const char*>(path, 0);
        voiced = name && reinterpret_cast<LocateFn>(FileFinderLocate)(name, nullptr, 0, -1);
        reinterpret_cast<StringFn>(BSStringDestroy)(path, nullptr);
      }

      reinterpret_cast<DestroyListFn>(ResponseListDestroy)(&responses, nullptr);
      return voiced;
    }

    bool hasVoicedLine(uint8_t* actor, uint8_t* player, uint32_t topicIndex) {
      void* topic = reinterpret_cast<GetTopicFn>(TopicGetTopic)(DialogueTypeTopic, topicIndex);

      if (!topic)
        return false;

      for (uint32_t i = 0; i < VoicedLineTries; i++) {
        uint8_t* info = reinterpret_cast<MatchingInfoFn>(TopicGetMatchingInfo)(topic, nullptr, actor, player);

        if (!info)
          return false;

        if (isVoiced(actor, topic, info))
          return true;
      }

      return false;
    }

    // taken: the hand has just taken him (the game's comment timer does not wait then, as upstream's first line)
    void speak(uint8_t* actor, uint8_t* player, bool taken) {
      uint32_t id = field<uint32_t>(actor, VrGame::FormId);
      auto silent = g_silentUntil.find(id);

      if (silent != g_silentUntil.end() && now() < silent->second)
        return;

      if (!taken && *commentTimer() > 0.0f)
        return;

      if ((g_complainer == id && test(ActorIsTalking, actor)) || !canComment(actor))
        return;

      const Topic* chosen = nullptr;

      for (uint32_t i = 0; i < std::size(Topics) && !chosen; i++) {
        const Topic& candidate = Topics[(g_nextTopic + i) % std::size(Topics)];

        if (hasVoicedLine(actor, player, candidate.index))
          chosen = &candidate;
      }

      if (g_logs < MaxLogs) {
        g_logs++;
        Logger::info(chosen ? str::format("VR: Held NPC voice: ", hexId(id), taken ? " (just taken)" : " (still held)", " says its line for ", chosen->name)
                            : str::format("VR: Held NPC voice: ", hexId(id), " has no recorded line to say"));
      }

      // Not asked again for a while either way
      for (auto e = g_silentUntil.begin(); e != g_silentUntil.end(); )
        e = now() < e->second ? std::next(e) : g_silentUntil.erase(e);

      g_silentUntil[id] = now() + commentInterval();

      if (!chosen)
        return;

      g_nextTopic = (uint32_t(chosen - Topics) + 1) % std::size(Topics);
      void* topic = reinterpret_cast<GetTopicFn>(TopicGetTopic)(DialogueTypeTopic, chosen->index);

      // StartGreetingPlayer is silent during the cooldown of the last greeting of any actor, and starts it anew
      *reinterpret_cast<float*>(player + PlayerLastHelloTime) = -1.0f;
      reinterpret_cast<GreetFn>(ActorStartGreetingPlayer)(actor, nullptr, topic);
      g_complainer = id;
      *commentTimer() = commentInterval();
    }

  }


  void vrNpcVoiceConfigure(bool on) {
    g_enabled = on;

    if (!on)
      Logger::info("VR: Held NPC voice off (d3d9.vrHeldNpcSpeaks False)");
  }


  void vrNpcVoiceOnMainLoop() {
    if (!g_enabled)
      return;

    uint8_t* player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);

    if (!player) {
      g_heldBefore[0] = g_heldBefore[1] = 0;
      return;
    }

    for (uint32_t h = 0; h < 2; h++) {
      uintptr_t actor = vrNpcTouchHeldPerson(h);
      bool taken = actor && actor != g_heldBefore[h] && actor != g_heldBefore[h ^ 1u];
      g_heldBefore[h] = actor;

      // Once per actor when both hands hold him
      if (!actor || (h == 1 && actor == vrNpcTouchHeldPerson(0)) || vrNpcTouchIsDead(actor) || !found())
        continue;

      speak(reinterpret_cast<uint8_t*>(actor), player, taken);
    }
  }

}
