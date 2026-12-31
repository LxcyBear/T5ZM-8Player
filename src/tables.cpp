#include <xtl.h>
#include <stddef.h>
#include <string.h>
#include "patch_sites.h"
#include "tables.h"

extern "C" void DbgPrint(const char *format, ...);
extern "C" BOOL MmIsAddressValid(PVOID address);

// Which groups of changes to make: 1 client, 2 game tables, 4 snapshots, 8 more than 4 players,
// 16 client actors. Only tests leave some out.
#ifndef TEST_GROUPS
#define TEST_GROUPS 31
#endif
#pragma warning(disable : 4127) // conditions on TEST_GROUPS are constant

namespace
{
const int MAX_CLIENTS = 8;

// Player data of the game code (gclient_t).
__declspec(align(128)) char clients[MAX_CLIENTS * 0x1D28];

// The animation state of the 32 actors (zombies) sits right behind that of the 4 players in bgs_t. Moved out, its old
// place takes players 5 to 8. The client's own copy moves to the end of cg_t, which is made bigger.
const unsigned int ACTOR_INFO_SIZE = 32 * 0x47C;
__declspec(align(128)) char actors[ACTOR_INFO_SIZE];
const unsigned int LEVEL_BGS = 0x82DAA268;
const unsigned int BGS_ACTORS = 0x1850;

// The physics objects of the players. The game's own constructor may run before or after this module changes the code,
// so the module sets them up itself.
struct Physics
{
    char pad_000[0x260];
    unsigned int methods;
    char pad_264[0x270 - 0x264];
    float low[4], high[4];
    char pad_290[0x2E0 - 0x290];
    int count;
    char active;
    char pad_2E5[0x930 - 0x2E5];
    char hasSpeed;
    char pad_931[0x940 - 0x931];
};
static_assert(sizeof(Physics) == 0x940, "Physics");
__declspec(align(128)) Physics physics[MAX_CLIENTS];
const unsigned int PHYSICS_METHODS = 0x82015C78;
const float *const PHYSICS_LOW = reinterpret_cast<const float *>(0x82015C5C);
const float *const PHYSICS_HIGH = reinterpret_cast<const float *>(0x82015C58);

// Client: when the name over each player was last seen, and the names to draw in this frame.
struct Names
{
    int timers[MAX_CLIENTS][4];
    char pad_080[0x700 - 0x80];
    int actors[0x80][4];
};
struct NameList
{
    int entries[236][4];
    int pad_EC0[2];
    int count;
};
static_assert(offsetof(Names, actors) == 0x700 && offsetof(NameList, count) == 0xEC8, "names");
Names names;
NameList nameList;

// Client: the order of the scoreboard and of the points list, and the points shown.
int scoreOrder[MAX_CLIENTS][2], scoresShown[MAX_CLIENTS];

// Server: two counters of each player.
int counterA[MAX_CLIENTS], counterB[MAX_CLIENTS];

// Arrays of the server with an entry for each player. The code also uses the address of the word in front of some.
struct Snapshots
{
    int nextEntities[MAX_CLIENTS], nextClients[MAX_CLIENTS], nextActors[MAX_CLIENTS], nextAnims[MAX_CLIENTS];
    int before1;
    void *entities[MAX_CLIENTS];
    int before2;
    void *clients[MAX_CLIENTS];
    int before3;
    void *actors[MAX_CLIENTS];
    int before4;
    void *anims[MAX_CLIENTS];
    int messages[MAX_CLIENTS][13]; // msg_t of each player's next snapshot
    // what the worker threads read
    int jobNextEntities[MAX_CLIENTS];
    void *jobEntities[MAX_CLIENTS], *jobClients[MAX_CLIENTS], *jobActors[MAX_CLIENTS], *jobAnims[MAX_CLIENTS];
    char keys[MAX_CLIENTS][0x24]; // address and key of each player's console, for the lobby
};
__declspec(align(128)) Snapshots snapshots;

#ifdef LOBBY
// The game unpacks a lobby message here. Its old place holds the lobby members now.
__declspec(align(16)) char lobbyBuffer[0x10000];
#endif

// Com_Error's call that makes its text, and the last 4 instructions of the unused function.
const unsigned int ERROR_CALL = 0x82313304, ERROR_FORMAT = 0x825EADE0, ERROR_JUMP = 0x8253A69C;
const unsigned int VOICE_POOL = 0x82635688, VOICE_POOL_NONE = 0xFFFFFFFF, VOICE_ENGINE = 0x823AD880;

struct Jump
{
    unsigned int address, original, target;
};
#define JUMP(address, original, table, offset)                                                                         \
    {address, original, reinterpret_cast<unsigned int>(&snapshots.table) + (offset)},
const Jump JUMPS[] = {JUMP_SITES(JUMP)};

// The end of the function that finds an actor's entry through the bgs_t the thread works on (r10; r11 = entry number).
// Not a hook in C++: its callers know which registers it leaves alone and keep values in them.
const unsigned int FIND_ACTOR = 0x8214A568, FIND_ACTOR_ORIGINAL = 0x1D6B047C;
const int FIND_ACTOR_WORDS = 13;
// The two calls of Scr_AddSourceBuffer. Not a hook on the function: CodXe hooks it too and gives out a map's own scripts without calling the
// next hook, so which scripts we got to see depended on who came last (on a console: CodXe).
const unsigned int SCRIPT_CALLS[] = {0x8241C7B0, 0x8242539C}, SCRIPT_FUNCTION = 0x824267F0;
const int SCRIPT_WORDS = 4;
static_assert(sizeof(JUMPS) / sizeof(JUMPS[0]) * 12 + (FIND_ACTOR_WORDS + SCRIPT_WORDS) * 4 <= UNUSED_CODE_SIZE, "jumps");

unsigned int Read(unsigned int address)
{
    return *reinterpret_cast<volatile unsigned int *>(address);
}

void Write(unsigned int address, unsigned int value)
{
    *reinterpret_cast<volatile unsigned int *>(address) = value;
    tables::Flush(reinterpret_cast<void *>(address), 4);
}

unsigned int Branch(unsigned int from, unsigned int to)
{
    return 0x48000000 | ((to - from) & 0x03FFFFFC);
}

// What the code has to load, seen from the address it loads now.
void WriteFarJump(unsigned int address, const void *target)
{
    const unsigned int to = reinterpret_cast<unsigned int>(target);
    Write(address, 0x3D600000 | to >> 16);          // lis r11, high
    Write(address + 4, 0x616B0000 | (to & 0xFFFF)); // ori r11, r11, low
    Write(address + 8, 0x7D6903A6);                 // mtctr r11
    Write(address + 12, 0x4E800420);                // bctr
}

unsigned int AddressOf(Table table)
{
    switch (table)
    {
    case CLIENTS:
        return reinterpret_cast<unsigned int>(clients);
    case ACTORS:
        return reinterpret_cast<unsigned int>(actors) - BGS_ACTORS;
    case PHYSICS:
        return reinterpret_cast<unsigned int>(physics);
    case NAME_TIMERS:
        return reinterpret_cast<unsigned int>(names.timers);
    case NAME_ACTORS:
        return reinterpret_cast<unsigned int>(names.actors);
    case NAME_LIST:
        return reinterpret_cast<unsigned int>(&nameList);
    case NAME_COUNT:
        return reinterpret_cast<unsigned int>(&nameList.count);
    case SCORE_ORDER:
        return reinterpret_cast<unsigned int>(scoreOrder);
    case SCORES_SHOWN:
        return reinterpret_cast<unsigned int>(scoresShown);
    case COUNTER_A:
        return reinterpret_cast<unsigned int>(counterA) - 0x11750;
    case COUNTER_B:
        return reinterpret_cast<unsigned int>(counterB) - 0x11760;
#ifdef LOBBY
    case LOBBY_BUFFER:
        return reinterpret_cast<unsigned int>(lobbyBuffer);
#endif
    }
    return 0;
}

unsigned int FirstWord(unsigned int address)
{
    return MmIsAddressValid(reinterpret_cast<void *>(address)) ? Read(address) : 0;
}

bool Expect(unsigned int address, unsigned int original)
{
    const unsigned int now = FirstWord(address); // 0 while that part of the game is not in memory yet
    if (now == original)
        return true;
    static int reported;
    if (reported++ < 3)
        DbgPrint("[t5_8p] %08X is %08X instead of %08X: not yet\n", address, now, original);
    return false;
}
} // namespace

// No processor may go on with old instructions it has in its cache.
static __declspec(naked) __declspec(noinline) void ForgetInstructions(const void *)
{
    __emit(0x7C001FAC); // icbi 0, r3
    __emit(0x4E800020); // blr
}

namespace tables
{
void Flush(const void *address, unsigned int size)
{
    const char *line = reinterpret_cast<const char *>(reinterpret_cast<unsigned int>(address) & ~127u);
    for (const char *end = static_cast<const char *>(address) + size; line < end; line += 128)
        __dcbst(0, line);
    __sync();
    for (line = reinterpret_cast<const char *>(reinterpret_cast<unsigned int>(address) & ~127u); line < static_cast<const char *>(address) + size;
         line += 128)
        ForgetInstructions(line);
    __sync();
}

bool GameHasStarted()
{
    return FirstWord(VOICE_POOL) != VOICE_POOL_NONE;
}

bool GameIsUnpatched()
{
    if (TEST_GROUPS < 0)
        return false;
    return FirstWord(UNUSED_CODE) == UNUSED_CODE_FIRST &&
           FirstWord(0x823C6360) == 0x7D8802A6;
}

bool GameIsPatched()
{
    return FirstWord(UNUSED_CODE) != 0 && FirstWord(0x823C6360) >> 16 == 0x3C00;
}

bool Apply(const void *scriptLoader, const void *errorText)
{
    // On a console the game and its update come in bit by bit: when something does not fit yet, the caller tries again.
    for (int i = 0; i < ARRAYSIZE(PATCHES); ++i)
        if (!Expect(PATCHES[i].address, PATCHES[i].original))
            return false;
    for (int i = 0; i < ARRAYSIZE(ADDRESSES); ++i)
        if (!Expect(ADDRESSES[i].lis, ADDRESSES[i].lisOriginal) || !Expect(ADDRESSES[i].addi, ADDRESSES[i].addiOriginal))
            return false;
    for (int i = 0; i < ARRAYSIZE(JUMPS); ++i)
        if (!Expect(JUMPS[i].address, JUMPS[i].original))
            return false;
    if (!Expect(ERROR_CALL, Branch(ERROR_CALL, ERROR_FORMAT) | 1))
        return false;
    if (!Expect(FIND_ACTOR, FIND_ACTOR_ORIGINAL))
        return false;
    for (int i = 0; i < ARRAYSIZE(SCRIPT_CALLS); ++i)
        if (!Expect(SCRIPT_CALLS[i], Branch(SCRIPT_CALLS[i], SCRIPT_FUNCTION) | 1))
            return false;
    for (int i = 0; i < ARRAYSIZE(PATCHES); ++i)
        if (PATCHES[i].group & TEST_GROUPS)
            Write(PATCHES[i].address, PATCHES[i].patched);

    for (int i = 0; i < ((TEST_GROUPS & 2) ? ARRAYSIZE(ADDRESSES) : 0); ++i)
    {
        const AddressPatch &patch = ADDRESSES[i];
        const unsigned int target = AddressOf(patch.table);
        Write(patch.lis, (patch.lisOriginal & 0xFFFF0000) | ((target + 0x8000) >> 16));
        Write(patch.addi, (patch.addiOriginal & 0xFFFF0000) | (target & 0xFFFF));
    }

    memset(physics, 0, sizeof(physics));
    for (int i = 0; i < MAX_CLIENTS; ++i)
        physics[i].methods = PHYSICS_METHODS;
    ResetPhysics();

    unsigned int room = UNUSED_CODE;
    for (int i = 0; i < ((TEST_GROUPS & 4) ? ARRAYSIZE(JUMPS) : 0); ++i)
    {
        const unsigned int reg = JUMPS[i].original >> 21 & 31, target = JUMPS[i].target;
        Write(room, 0x3C000000 | reg << 21 | target >> 16);                      // lis reg, high
        Write(room + 4, 0x60000000 | reg << 21 | reg << 16 | (target & 0xFFFF)); // ori reg, reg, low
        Write(room + 8, Branch(room + 8, JUMPS[i].address + 4));
        Write(JUMPS[i].address, Branch(JUMPS[i].address, room));
        room += 12;
    }

    const unsigned int serverActors = reinterpret_cast<unsigned int>(actors);
    const unsigned int findActor[FIND_ACTOR_WORDS] = {
        0x1D6B047C,                          // mulli r11, r11, 0x47C
        0x3D200000 | LEVEL_BGS >> 16,        // lis r9, LEVEL_BGS
        0x61290000 | (LEVEL_BGS & 0xFFFF),   // ori r9, r9, LEVEL_BGS
        0x7F0A4840,                          // cmplw cr6, r10, r9
        0x419A0014,                          // beq cr6, server
        0x7D6B5214,                          // add r11, r11, r10
        0x3C6B0001,                          // addis r3, r11, 1
        0x386349D0,                          // addi r3, r3, 0x49D0 (cg+0xD0000 seen from the bgs_t at cg+0xBB630)
        0x4E800020,                          // blr
        0x3D200000 | serverActors >> 16,     // server: lis r9, actors
        0x61290000 | (serverActors & 0xFFFF), // ori r9, r9, actors
        0x7C6B4A14,                          // add r3, r11, r9
        0x4E800020,                          // blr
    };
    if ((TEST_GROUPS & 18) == 18)
    {
        for (int i = 0; i < FIND_ACTOR_WORDS; ++i)
            Write(room + i * 4, findActor[i]);
        Write(FIND_ACTOR, Branch(FIND_ACTOR, room));
        room += FIND_ACTOR_WORDS * 4;
    }
    WriteFarJump(room, scriptLoader);
    for (int i = 0; i < ARRAYSIZE(SCRIPT_CALLS); ++i)
        Write(SCRIPT_CALLS[i], Branch(SCRIPT_CALLS[i], room) | 1);

    WriteFarJump(ERROR_JUMP, errorText);
    Write(ERROR_CALL, Branch(ERROR_CALL, ERROR_JUMP) | 1);

#if LOBBY >= 2
    // The voice engine for 8 other players needs more than the 512 KB pool the game makes at its first allocation. If that was before us,
    // voice stays at 4 others.
    if (Read(VOICE_POOL) != VOICE_POOL_NONE)
    {
        for (int i = 0; i < ARRAYSIZE(PATCHES); ++i)
            if (PATCHES[i].address >= VOICE_ENGINE && PATCHES[i].address < VOICE_ENGINE + 0x108)
                Write(PATCHES[i].address, PATCHES[i].original);
        DbgPrint("[t5_8p] voice pool was made already: voice for 4 others\n");
    }
#endif

    DbgPrint("[t5_8p] %d patches, %d jumps\n", ARRAYSIZE(PATCHES), ARRAYSIZE(JUMPS));
    return true;
}

// The game does this for its 4 players.
void ResetPhysics()
{
    for (int i = 0; i < MAX_CLIENTS; ++i)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            physics[i].low[axis] = *PHYSICS_LOW;
            physics[i].high[axis] = *PHYSICS_HIGH;
        }
        physics[i].count = 0;
        physics[i].active = 0;
        physics[i].hasSpeed = 0;
    }
}

void ClearGame()
{
    memset(clients, 0, sizeof(clients));
    memset(actors, 0, sizeof(actors));
}

void ClearSnapshotCounters()
{
    memset(counterA, 0, sizeof(counterA));
    memset(counterB, 0, sizeof(counterB));
    memset(snapshots.nextEntities, 0, sizeof(snapshots.nextEntities));
    memset(snapshots.nextClients, 0, sizeof(snapshots.nextClients));
    memset(snapshots.nextActors, 0, sizeof(snapshots.nextActors));
    memset(snapshots.nextAnims, 0, sizeof(snapshots.nextAnims));
}

void CopyToJob()
{
    memcpy(snapshots.jobNextEntities, snapshots.nextEntities, sizeof(snapshots.jobNextEntities));
    memcpy(snapshots.jobEntities, snapshots.entities, sizeof(snapshots.jobEntities));
    memcpy(snapshots.jobClients, snapshots.clients, sizeof(snapshots.jobClients));
    memcpy(snapshots.jobActors, snapshots.actors, sizeof(snapshots.jobActors));
    memcpy(snapshots.jobAnims, snapshots.anims, sizeof(snapshots.jobAnims));
}
} // namespace tables
