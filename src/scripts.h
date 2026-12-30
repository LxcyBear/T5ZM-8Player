// The zombies scripts expect at most 4 players. Their text is adjusted while the game loads it.
#pragma once

namespace scripts
{
// Returns text itself, or an adjusted copy.
char *Adjust(const char *fileName, char *text);
} // namespace scripts
