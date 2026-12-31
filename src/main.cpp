// 8 player zombies for Call of Duty: Black Ops (Xbox 360, title update 11, default.xex).
// A plugin of its own: it needs no other module and runs next to CodXe.
#include <xtl.h>
#include <stdio.h>
#include <string.h>
#include "detour.h"
#include "lobby.h"
#include "scripts.h"
#include "tables.h"

extern "C" DWORD ExCreateThread(PHANDLE handle, DWORD stackSize, LPDWORD threadId, PVOID apiThreadStartup,
                                LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD creationFlags);
extern "C" VOID ExTerminateThread(DWORD exitCode);
extern "C" BOOL MmIsAddressValid(PVOID address);

typedef char dvar_s;

namespace
{
const int STOCK_MAX_CLIENTS = 4;
const int SUPPORTED_CLIENTS = 8;

const unsigned int CLIENT_SIZE = 0x3DCF8;
const unsigned int CLIENT_STATE = 0x0;
const unsigned int CLIENT_IS_TEST_CLIENT = 0x3C054; // no stats needed, no timeouts
const unsigned int CLIENT_READY = 0x4; // reported by the player's own console
const int CLIENT_READY_DONE = 10;      // the scripts start the match when every player has this
const int BOT_SPAWN_TIME = 1500;       // milliseconds
const int CS_CONNECTED = 2;
const int CS_ACTIVE = 4;
const int PROTOCOL = 3136;

struct netadr_t
{
    int type; // 0 is a bot: nothing is sent, and the game itself makes up its input every server frame
    unsigned char ip[4];
    unsigned short port;
    unsigned short pad;
    int handle;
};
static_assert(sizeof(netadr_t) == 0x10, "netadr_t");

struct usercmd_s
{
    int serverTime;
    char pad_04[0x34 - 0x4];
};
static_assert(sizeof(usercmd_s) == 0x34, "usercmd_s");

auto Cmd_TokenizeString = reinterpret_cast<void (*)(const char *text)>(0x823108D0);
auto Cmd_EndTokenizedString = reinterpret_cast<void (*)()>(0x82310900);
auto SV_DirectConnect = reinterpret_cast<void (*)(netadr_t from)>(0x823BFCD0);
auto SV_SendClientGameState = reinterpret_cast<void (*)(char *client)>(0x823BEAF8);
auto SV_ClientEnterWorld = reinterpret_cast<void (*)(char *client, const usercmd_s *cmd)>(0x823BF160);
auto NET_OutOfBandPrint = reinterpret_cast<int (*)(int socket, netadr_t to, const char *text)>(0x82414E78);
auto SV_RunFrame = reinterpret_cast<void (*)()>(0x823C6360);
// Allocates the memory that depends on the number of players, and sets com_maxclients.
auto CL_AllocPerClientMemory = reinterpret_cast<void (*)(int localClientNum, unsigned int flags)>(0x823D7F88);
auto Dvar_RegisterInt = reinterpret_cast<dvar_s *(*)(const char *name, int value, int minimum, int maximum,
                                                     unsigned int flags, const char *description)>(0x8237AE80);

const auto svs_time = reinterpret_cast<const int *>(0x8358B794);
const auto svs_clients = reinterpret_cast<char *const *>(0x8358B79C);
const auto com_maxclients = reinterpret_cast<char *const *>(0x83195ED8);

const auto systemlink = reinterpret_cast<char *const *>(0x836186B8);
const auto sv_mapname = reinterpret_cast<char *const *>(0x835A7464);

// Test players without having to type anything; only for test builds.
#ifndef DEFAULT_BOTS
#define DEFAULT_BOTS 0
#endif
const dvar_s *sv_testbots = nullptr;
int botCount = 0;
bool botsAdded = false;
int botsReadyTime = 0;
int lastTime = 0;

int IntValue(const void *dvar)
{
    return *reinterpret_cast<const int *>(static_cast<const char *>(dvar) + 0x18);
}

int &ClientInt(char *client, unsigned int offset)
{
    return *reinterpret_cast<int *>(client + offset);
}

// The dvar was registered with 4 as its maximum.
bool RaiseMaxClientsLimit()
{
    int *domain = reinterpret_cast<int *>(*com_maxclients + 0x58);
    if (domain[0] != 1 || (domain[1] != STOCK_MAX_CLIENTS && domain[1] != SUPPORTED_CLIENTS))
    {
        DbgPrint("[t5_8p] com_maxclients allows %d to %d, not changed\n", domain[0], domain[1]);
        return false;
    }
    domain[1] = SUPPORTED_CLIENTS;
    return true;
}

// The menus are a map with a server of their own.
bool InMenus()
{
    const char *map = *reinterpret_cast<const char **>(*sv_mapname + 0x18);
    return !map || !map[0] || strcmp(map, "frontend") == 0;
}

void RegisterDvars()
{
    if (sv_testbots)
        return;
    sv_testbots = Dvar_RegisterInt("sv_testbots", DEFAULT_BOTS, 0, SUPPORTED_CLIENTS - 1, 0, "Test players to add to a game");
}

void EnterWorld(char *client)
{
    SV_SendClientGameState(client);
    usercmd_s cmd = {};
    cmd.serverTime = *svs_time;
    SV_ClientEnterWorld(client, &cmd);
}

// Instead of _snprintf, which needs the C runtime (see ModuleEntry).
char *Append(char *to, const char *text)
{
    while (*text)
        *to++ = *text++;
    *to = 0;
    return to;
}

char *AppendNumber(char *to, unsigned int number)
{
    if (number >= 10)
        to = AppendNumber(to, number / 10);
    const char digit[2] = {static_cast<char>('0' + number % 10), 0};
    return Append(to, digit);
}

bool AddBot()
{
    char connect[256];
    char *end = connect;
    end = Append(end, "connect \"\\protocol\\");
    end = AppendNumber(end, PROTOCOL);
    end = Append(end, "\\challenge\\0\\xuid\\0\\name\\Bot");
    end = AppendNumber(end, botCount + 1);
    Append(end, "\\rate\\25000\\natType\\1\"");

    netadr_t address = {};
    address.port = static_cast<unsigned short>(botCount + 1);
    address.handle = 0x100 + botCount; // local players are told apart by this, and the host has 0

    const int maxClients = IntValue(*com_maxclients);
    int before[8] = {};
    for (int i = 0; i < maxClients && i < 8; ++i)
        before[i] = ClientInt(*svs_clients + i * CLIENT_SIZE, CLIENT_STATE);

    Cmd_TokenizeString(connect);
    SV_DirectConnect(address);
    Cmd_EndTokenizedString();

    for (int i = 0; i < maxClients && i < 8; ++i)
    {
        char *client = *svs_clients + i * CLIENT_SIZE;
        if (before[i] != 0 || ClientInt(client, CLIENT_STATE) != CS_CONNECTED)
            continue;
        ++botCount;
        ClientInt(client, CLIENT_IS_TEST_CLIENT) = 1;
        EnterWorld(client);
        DbgPrint("[t5_8p] bot %d in slot %d, state %d\n", botCount, i,
                 ClientInt(client, CLIENT_STATE));
        return true;
    }
    DbgPrint("[t5_8p] bot was refused\n");
    return false;
}

// Replies to a bot would arrive at the host's own client, which takes them as its own.
Detour NET_OutOfBandPrint_Detour;
int NET_OutOfBandPrint_Hook(int socket, netadr_t to, const char *text)
{
    if (to.type == 0)
    {
        DbgPrint("[t5_8p] to bot: %s\n", text);
        return 1;
    }
    return NET_OutOfBandPrint_Detour.GetOriginal<decltype(NET_OutOfBandPrint)>()(socket, to, text);
}

#if LOBBY >= 2
void KeepLobbySize();
#endif

Detour SV_RunFrame_Detour;
void SV_RunFrame_Hook()
{
    SV_RunFrame_Detour.GetOriginal<decltype(SV_RunFrame)>()();
#if LOBBY >= 2
    KeepLobbySize();
#endif

    const int time = *svs_time;
    if (!sv_testbots || IntValue(sv_testbots) == 0 || !*svs_clients || InMenus())
        return;
    if (time < lastTime)
        botsAdded = false; // a new game
    lastTime = time;

    if (ClientInt(*svs_clients, CLIENT_STATE) != CS_ACTIVE)
        return;

    // All at once and as soon as the host is in: spawn points and starting points are given out only once, to
    // the players who are there when the scripts start the match.
    if (!botsAdded)
    {
        botsAdded = true;
        botsReadyTime = time + BOT_SPAWN_TIME;
        botCount = 0;
        for (int i = 1; i < IntValue(*com_maxclients); ++i)
        {
            // A restarted map keeps its players, but the scripts have to set them up again.
            char *client = *svs_clients + i * CLIENT_SIZE;
            if (ClientInt(client, CLIENT_STATE) == 0 || !ClientInt(client, CLIENT_IS_TEST_CLIENT))
                continue;
            ++botCount;
            if (ClientInt(client, CLIENT_STATE) != CS_ACTIVE)
                EnterWorld(client);
            ClientInt(client, CLIENT_READY) = 0;
            DbgPrint("[t5_8p] bot kept in slot %d, state %d\n", i,
                     ClientInt(client, CLIENT_STATE));
        }
        while (botCount < IntValue(sv_testbots) && AddBot())
        {
        }
    }

    // The match starts when everybody is ready. Ready before the scripts have spawned them, players miss the
    // starting points.
    if (botsReadyTime != 0 && time >= botsReadyTime)
    {
        botsReadyTime = 0;
        for (int i = 1; i < IntValue(*com_maxclients); ++i)
        {
            char *client = *svs_clients + i * CLIENT_SIZE;
            if (ClientInt(client, CLIENT_STATE) == CS_ACTIVE && ClientInt(client, CLIENT_IS_TEST_CLIENT))
                ClientInt(client, CLIENT_READY) = CLIENT_READY_DONE;
        }
        DbgPrint("[t5_8p] bots ready at %d\n", time);
    }
}

Detour CL_AllocPerClientMemory_Detour;
void CL_AllocPerClientMemory_Hook(int localClientNum, unsigned int flags)
{
    RegisterDvars();
    botCount = lastTime = botsReadyTime = 0;
    botsAdded = false;
    RaiseMaxClientsLimit();

    // A solo game has 1 slot. For test players, size it like a system link game, only for this call.
    char &isSystemLink = (*systemlink)[0x18];
    const char wasSystemLink = isSystemLink;
    if (IntValue(sv_testbots) > 0)
        isSystemLink = 1;
    CL_AllocPerClientMemory_Detour.GetOriginal<decltype(CL_AllocPerClientMemory)>()(localClientNum, flags);
    isSystemLink = wasSystemLink;

    DbgPrint("[t5_8p] memory for %d players, bots wanted %d\n", IntValue(*com_maxclients),
             IntValue(sv_testbots));
}

// Functions whose arguments are only passed on.
typedef int (*Generic)(int, int, int, int, int, int, int, int);

Detour G_InitGame_Detour;
int G_InitGame_Hook(int a, int b, int c, int d, int e, int f, int g, int h)
{
    tables::ClearGame();
    return G_InitGame_Detour.GetOriginal<Generic>()(a, b, c, d, e, f, g, h);
}

Detour G_ShutdownGame_Detour;
int G_ShutdownGame_Hook(int a, int b, int c, int d, int e, int f, int g, int h)
{
    tables::ResetPhysics();
    return G_ShutdownGame_Detour.GetOriginal<Generic>()(a, b, c, d, e, f, g, h);
}

Detour SV_SpawnServer_Detour;
int SV_SpawnServer_Hook(int a, int b, int c, int d, int e, int f, int g, int h)
{
    tables::ClearSnapshotCounters();
    return SV_SpawnServer_Detour.GetOriginal<Generic>()(a, b, c, d, e, f, g, h);
}

// Hands the server's tables to the worker threads that build the snapshots.
Detour SV_SetupSnapshotJob_Detour;
int SV_SetupSnapshotJob_Hook(int a, int b, int c, int d, int e, int f, int g, int h)
{
    const int result = SV_SetupSnapshotJob_Detour.GetOriginal<Generic>()(a, b, c, d, e, f, g, h);
    tables::CopyToJob();
    return result;
}

// The game has colours for 4 players.
Detour CG_GetPlayerColor_Detour;
void CG_GetPlayerColor_Hook(int clientNum, const char *dvarName, float *color)
{
    static const float MORE[4][3] = {{1.0f, 0.5f, 0.1f}, {0.75f, 0.45f, 1.0f}, {0.3f, 1.0f, 1.0f}, {1.0f, 0.55f, 0.8f}};
    CG_GetPlayerColor_Detour.GetOriginal<void (*)(int, const char *, float *)>()(clientNum & 3, dvarName, color);
    if (clientNum > 3 && clientNum < SUPPORTED_CLIENTS)
        memcpy(color, MORE[clientNum - 4], sizeof(MORE[0]));
}

// Called instead of the game's function, which may be hooked by CodXe: the text we get is the one that will be used.
// Every error of the game, in the debug output with the functions it came from. args is Com_Error's own va_list: 0x20 above its caller's stack.
int ErrorText(char *text, int size, const char *format, char *args)
{
    typedef int (*Format_t)(char *, int, const char *, char *);
    const int result = reinterpret_cast<Format_t>(0x825EADE0)(text, size, format, args);
    text[size - 1] = 0;
    unsigned int from[6] = {0};
    char *stack = args - 0x20;
    for (int i = 0; i < ARRAYSIZE(from); ++i)
    {
        if ((reinterpret_cast<unsigned int>(stack) & 7) || !MmIsAddressValid(stack - 8) || !MmIsAddressValid(stack))
            break;
        from[i] = *reinterpret_cast<unsigned int *>(stack - 8);
        char *const next = *reinterpret_cast<char **>(stack);
        if (next <= stack)
            break;
        stack = next;
    }
    DbgPrint("[t5_8p] game error from %08X %08X %08X %08X %08X %08X: %.300s\n", from[0], from[1], from[2], from[3], from[4], from[5], text);
    return result;
}

char *AddSourceBuffer(int inst, const char *filename, const char *extFilename, const char *codePos, bool archive)
{
    typedef char *(*Scr_AddSourceBuffer_t)(int, const char *, const char *, const char *, bool);
    return scripts::Adjust(extFilename, reinterpret_cast<Scr_AddSourceBuffer_t>(0x824267F0)(inst, filename, extFilename,
                                                                                         codePos, archive));
}

#if LOBBY >= 2
// Private and system link lobbies hold 8 players. Everything on Xbox Live that finds its players by itself keeps 4: the others there do
// not have this module.
const auto party_maxplayers = reinterpret_cast<char *const *>(0x83649A58);
const auto xblive_privatematch = reinterpret_cast<char *const *>(0x83195F3C);
const auto xblive_rankedmatch = reinterpret_cast<char *const *>(0x831544C4);
auto Dvar_SetInt = reinterpret_cast<void (*)(void *dvar, int value)>(0x8237B768);

void SetLobbySize(int size)
{
    if (IntValue(*party_maxplayers) != size)
        Dvar_SetInt(*party_maxplayers, size);
}

// The configuration file that runs when a lobby opens sets 4 again: the lobby we host keeps the size it was made with.
void KeepLobbySize()
{
    const char *const lobby = reinterpret_cast<const char *>(0x83649F38);
    const int *const session = *reinterpret_cast<const int *const *>(lobby);
    if (!session || !session[1] || !*reinterpret_cast<const int *>(lobby + 0x1B08) || !*reinterpret_cast<const int *>(lobby + 0x1B00))
        return;
    const int size = session[0x50 / 4] + session[0x54 / 4];
    if (size == STOCK_MAX_CLIENTS || size == SUPPORTED_CLIENTS)
        SetLobbySize(size);
}

Detour OpenGameLobby_Detour;
void OpenGameLobby_Hook()
{
    const bool is8 = !(*xblive_rankedmatch)[0x18] && ((*xblive_privatematch)[0x18] || (*systemlink)[0x18]);
    SetLobbySize(is8 ? SUPPORTED_CLIENTS : STOCK_MAX_CLIENTS);
    OpenGameLobby_Detour.GetOriginal<void (*)()>()();
    KeepLobbySize();
    DbgPrint("[t5_8p] lobby for %d players\n", IntValue(*party_maxplayers));
}

// The party of friends that goes from one lobby to the next, also into public games.
Detour OpenOwnParty_Detour, OpenOwnPartySystemLink_Detour;
void OpenOwnParty_Hook()
{
    SetLobbySize(STOCK_MAX_CLIENTS);
    OpenOwnParty_Detour.GetOriginal<void (*)()>()();
}
void OpenOwnPartySystemLink_Hook()
{
    SetLobbySize(STOCK_MAX_CLIENTS);
    OpenOwnPartySystemLink_Detour.GetOriginal<void (*)()>()();
}
#endif

struct Hook
{
    Detour *detour;
    unsigned int address;
    const void *target;
    bool installed; // the copied instructions stay valid when the game is started again
};
Hook hooks[] = {
    {&CL_AllocPerClientMemory_Detour, 0x823D7F88, CL_AllocPerClientMemory_Hook},
    {&NET_OutOfBandPrint_Detour, 0x82414E78, NET_OutOfBandPrint_Hook},
    {&SV_RunFrame_Detour, 0x823C6360, SV_RunFrame_Hook},
    {&G_InitGame_Detour, 0x8226A7A0, G_InitGame_Hook},
    {&G_ShutdownGame_Detour, 0x82269A88, G_ShutdownGame_Hook},
    {&SV_SpawnServer_Detour, 0x823C2B28, SV_SpawnServer_Hook},
    {&SV_SetupSnapshotJob_Detour, 0x823C9B68, SV_SetupSnapshotJob_Hook},
    {&CG_GetPlayerColor_Detour, 0x82401670, CG_GetPlayerColor_Hook},
#if LOBBY >= 2
    {&OpenGameLobby_Detour, 0x823DC058, OpenGameLobby_Hook},
    {&OpenOwnParty_Detour, 0x823DC1D8, OpenOwnParty_Hook},
    {&OpenOwnPartySystemLink_Detour, 0x823DAD68, OpenOwnPartySystemLink_Hook},
#endif
};

DWORD WINAPI NotifyThread(LPVOID)
{
    Sleep(1000);
    typedef void (*XNotifyQueueUI_t)(DWORD type, DWORD user, ULONGLONG areas, const WCHAR *text, void *context);
    const XNotifyQueueUI_t queue = reinterpret_cast<XNotifyQueueUI_t>(
        GetProcAddress(GetModuleHandle("xam.xex"), reinterpret_cast<const char *>(656)));
    if (queue)
        queue(34, 0xFF, 1, // exclamation mark, any user, system area
               L"Open Source Modding Forever - Love from the CodXe Community", NULL);
    ExTerminateThread(0); // started without the runtime around it: must not return
    return 0;
}

const DWORD SYSTEM_THREAD = 0x2;  // outlives the game
const DWORD TITLE_THREAD = 0x100; // needed for notifications on a console

void StartThread(LPTHREAD_START_ROUTINE start, DWORD flags)
{
    HANDLE thread = NULL;
    DWORD id = 0;
    ExCreateThread(&thread, 0, &id, NULL, start, NULL, flags);
    if (thread)
        CloseHandle(thread);
}

void InstallWhenLoaded()
{
    if (!tables::GameIsUnpatched())
        return;
    const bool wasRunning = tables::GameHasStarted();
    if (!tables::Apply(AddSourceBuffer, ErrorText))
        return;
    sv_testbots = nullptr;
    for (int i = 0; i < ARRAYSIZE(hooks); ++i)
    {
        Hook &hook = hooks[i];
        void *address = reinterpret_cast<void *>(hook.address);
        if (hook.installed)
            Detour::WriteFarBranch(address, hook.target, false, false);
        else
        {
            *hook.detour = Detour(address, hook.target);
            hook.installed = hook.detour->Install();
        }
        tables::Flush(address, 16);
    }
    DbgPrint("[t5_8p] installed at %u, the game %s\n", GetTickCount(), wasRunning ? "WAS RUNNING ALREADY" : "had not started");
    StartThread(NotifyThread, TITLE_THREAD);
}

// On a console the plugin is loaded at boot, long before the game, and stays when the game is closed.
// The game has to be changed between the moment its code is complete and its first instruction. At normal priority the loader kept this
// thread waiting until the game had been running for a second.
DWORD WINAPI Watch(LPVOID)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (;;)
    {
        InstallWhenLoaded();
        Sleep(tables::GameIsPatched() ? 20 : 1);
    }
}
} // namespace

// The entry point of the file, instead of the C runtime's. A console loads this plugin at boot in the system process, where the runtime
// would reserve a thread slot (TLS) for itself; in the game that number is one of the game's own slots, and at every thread that starts or
// ends the runtime would write to it or free what is in it. So: no C runtime here, and nothing that needs it (printf, malloc, new, atexit).
// The constructors of the Detour objects are not run either: they do nothing but register destructors.
extern "C" __declspec(safebuffers) BOOL WINAPI ModuleEntry(HANDLE, DWORD reason, LPVOID)
{
    static LONG started;
    if (reason == DLL_PROCESS_ATTACH && InterlockedCompareExchange(&started, 1, 0) == 0)
    {
        DbgPrint("[t5_8p] loaded\n");
        InstallWhenLoaded(); // Xenia loads plugins together with the game: be done before its first instruction
        StartThread(Watch, SYSTEM_THREAD);
    }
    return TRUE;
}
