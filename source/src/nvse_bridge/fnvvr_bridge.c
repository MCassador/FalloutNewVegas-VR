/*
 * FNVVR's bridge to xNVSE (27/10): a plugin that does nothing but keep xNVSE's script interface (QueryInterface 6),
 * for FNVVR's d3d9.dll to run small scripts (GetItemCount, EquipItem, PlaceAtMe...) on the game's main thread, as
 * FNVVRMC (LIME99902) does from its own plugin. The d3d9.dll finds it with GetModuleHandle and FnvvrNvseScript.
 * Also calls the d3d9.dll's function each MainGameLoop (FnvvrSetMainLoop), for what must not run mid-frame (moving
 * the player while climbing).
 */
#include <stdbool.h>
#include <stdint.h>

typedef uint32_t PluginHandle;

typedef struct NVSEInterface {
  uint32_t nvseVersion;
  uint32_t runtimeVersion;
  uint32_t editorVersion;
  uint32_t isEditor;
  void    *RegisterCommand;
  void    *SetOpcodeBase;
  void   *(*QueryInterface)(uint32_t id);
  PluginHandle (*GetPluginHandle)(void);
} NVSEInterface;

typedef struct NVSEMessage {
  const char *sender;
  uint32_t    type;
  uint32_t    dataLen;
  void       *data;
} NVSEMessage;

typedef void (*EventCallback)(NVSEMessage *msg);

typedef struct NVSEMessagingInterface {
  uint32_t version;
  bool   (*RegisterListener)(PluginHandle listener, const char *sender, EventCallback handler);
  void    *Dispatch;
} NVSEMessagingInterface;

typedef struct PluginInfo {
  uint32_t    infoVersion;
  const char *name;
  uint32_t    version;
} PluginInfo;

#define RUNTIME_VERSION_1_4_0_525 0x040020D0u
#define INTERFACE_MESSAGING       2u
#define INTERFACE_SCRIPT          6u
#define MESSAGE_MAIN_GAME_LOOP    20u

static void    *g_script  = 0;
static uint32_t g_runtime = 0;
static bool     g_listens = false;
static void   (*volatile g_mainLoop)(void) = 0;

static void onMessage(NVSEMessage *msg) {
  void (*loop)(void) = g_mainLoop;

  if (msg && msg->type == MESSAGE_MAIN_GAME_LOOP && loop)
    loop();
}

__declspec(dllexport) bool NVSEPlugin_Query(const NVSEInterface *nvse, PluginInfo *info) {
  info->infoVersion = 1;
  info->name        = "FNVVR_Bridge";
  info->version     = 1;
  return !nvse->isEditor && nvse->runtimeVersion == RUNTIME_VERSION_1_4_0_525;
}

__declspec(dllexport) bool NVSEPlugin_Load(const NVSEInterface *nvse) {
  g_runtime = nvse->runtimeVersion;
  g_script  = nvse->QueryInterface(INTERFACE_SCRIPT);

  NVSEMessagingInterface *messaging = (NVSEMessagingInterface *)nvse->QueryInterface(INTERFACE_MESSAGING);
  g_listens = messaging && messaging->RegisterListener(nvse->GetPluginHandle(), "NVSE", onMessage);
  return true;
}

/* xNVSE's NVSEScriptInterface, or null before the plugin is loaded */
__declspec(dllexport) void *FnvvrNvseScript(void) {
  return g_script;
}

/* The d3d9.dll's function, called each MainGameLoop; false when xNVSE's messages are not heard */
__declspec(dllexport) bool FnvvrSetMainLoop(void (*loop)(void)) {
  g_mainLoop = loop;
  return g_listens;
}
