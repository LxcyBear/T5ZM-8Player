#include <xtl.h>
#include <string.h>
#include "scripts.h"

extern "C" void DbgPrint(const char *format, ...);

namespace
{
auto Hunk_AllocateTempMemoryHighInternal = reinterpret_cast<void *(*)(int size)>(0x823733E8);

struct Rule
{
    const char *file; // end of the file name; empty: every script
    const char *find; // spaces and line breaks do not matter
    const char *replace;
};

const Rule RULES[] = {
    // Maps have 4 starting points: players 5 to 8 start half way between two of them.
    {"maps/_zombiemode.gsc", "players[i] setorigin( structs[i].origin );",
     "spot_a = structs[i % structs.size]; spot_b = structs[( i + int( i / structs.size ) ) % structs.size]; "
     "players[i] setorigin( vector_scale( spot_a.origin + spot_b.origin, 0.5 ) );"},
    {"maps/_zombiemode.gsc", "players[i] setplayerangles( structs[i].angles );",
     "players[i] setplayerangles( structs[i % structs.size].angles );"},
    {"maps/_zombiemode.gsc", "players[i].spectator_respawn = structs[i];",
     "players[i].spectator_respawn = structs[i % structs.size];"},
    // Character, arms, favourite weapons and respawn point: players 5 to 8 share those of 1 to 4.
    {"maps/_zombiemode.gsc", "player.entity_num = player GetEntityNumber();",
     "player.entity_num = ( player GetEntityNumber() ) % 4;"},
    {"maps/_zombiemode_load.gsc", "self.entity_num = self GetEntityNumber();",
     "self.entity_num = ( self GetEntityNumber() ) % 4;"},
    {"maps/_loadout.gsc", "entity_num = self GetEntityNumber();", "entity_num = ( self GetEntityNumber() ) % 4;"},
    // Maps give out their characters and arms with a switch on the player number that knows 0 to 3. An empty file
    // name means every script, so this works for any map: player 5 gets what the map gives player 1, and so on.
    {"", "switch( entity_num )", "switch( entity_num % 4 )"},
    {"", "switch( self.entity_num )", "switch( self.entity_num % 4 )"},
    // A map that names no characters gets a marine whose model is not on the console, so nobody has a body. Use the
    // characters of Kino der Toten instead. Maps with their own characters never get here.
    {"maps/_loadout.gsc", "mptype\\player_t5_zm::precache();", "mptype\\player_t5_zm_theater::precache();"},
    {"maps/_loadout.gsc", "case 0: character\\c_usa_marine_michael_carter_player_zm::main();",
     "case 0: character\\c_usa_dempsey_zt::main();"},
    {"maps/_loadout.gsc", "case 1: character\\c_usa_marine_michael_carter_player_zm::main();",
     "case 1: character\\c_rus_nikolai_zt::main();"},
    {"maps/_loadout.gsc", "case 2: character\\c_usa_marine_michael_carter_player_zm::main();",
     "case 2: character\\c_jap_takeo_zt::main();"},
    {"maps/_loadout.gsc", "case 3: character\\c_usa_marine_michael_carter_player_zm::main();",
     "case 3: character\\c_ger_richtofen_zt::main();"},
    // There are only values for 1 to 4 players.
    {"maps/_zombiemode.gsc", "\"zombie_score_start_\"+players.size+\"p\"",
     "\"zombie_score_start_\"+int( min( players.size, 4 ) )+\"p\""},
    {"maps/_zombiemode.gsc", "\"zombie_team_score_start_\"+players.size+\"p\"",
     "\"zombie_team_score_start_\"+int( min( players.size, 4 ) )+\"p\""},
    {"maps/_zombiemode_powerups.gsc", "\"zombie_score_start_\"+players.size+\"p\"",
     "\"zombie_score_start_\"+int( min( players.size, 4 ) )+\"p\""},
    // Kino der Toten: the projection room has 4 places.
    {"maps/zombie_theater_teleporter.gsc", "slot = i;", "slot = i % 4;"},
    {"maps/zombie_theater_teleporter.gsc", "desired_origin = dest_room[i].origin",
     "desired_origin = dest_room[i % 4].origin"},
};

bool IsSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

char Lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
}

bool SameText(const char *a, const char *b)
{
    while (*a && Lower(*a) == Lower(*b))
        ++a, ++b;
    return Lower(*a) == Lower(*b);
}

bool EndsWith(const char *text, const char *end)
{
    const size_t a = strlen(text), b = strlen(end);
    return a >= b && SameText(text + a - b, end);
}

// Length of the text that matches, or 0.
size_t Match(const char *text, const char *find)
{
    const char *at = text;
    while (*find)
    {
        if (IsSpace(*find))
        {
            ++find;
            continue;
        }
        while (IsSpace(*at))
            ++at;
        if (*at != *find)
            return 0;
        ++at;
        ++find;
    }
    return at - text;
}
} // namespace

namespace scripts
{
char *Adjust(const char *fileName, char *text)
{
    if (!fileName || !text)
        return text;
    for (int i = 0; i < ARRAYSIZE(RULES); ++i)
    {
        const Rule &rule = RULES[i];
        if (!EndsWith(fileName, rule.file))
            continue;
        const size_t newLength = strlen(rule.replace);
        int count = 0;
        size_t length = 0;
        for (const char *at = text; *at;)
        {
            const size_t matched = *at == rule.find[0] ? Match(at, rule.find) : 0;
            count += matched != 0;
            length += matched ? newLength : 1;
            at += matched ? matched : 1;
        }
        if (count != 0 || rule.file[0])
            DbgPrint("[t5_8p] script %s: change %d made %d times\n", fileName, i, count);
        if (count == 0)
            continue;
        char *copy = static_cast<char *>(Hunk_AllocateTempMemoryHighInternal(length + 1));
        if (!copy)
            return text;
        char *to = copy;
        for (const char *at = text; *at;)
        {
            const size_t matched = *at == rule.find[0] ? Match(at, rule.find) : 0;
            if (matched)
            {
                memcpy(to, rule.replace, newLength);
                to += newLength;
                at += matched;
            }
            else
                *to++ = *at++;
        }
        *to = 0;
        text = copy;
    }
    return text;
}
} // namespace scripts
