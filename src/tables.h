// The game's tables with room for 4 players: where the bigger ones are, and the code patches that make it use them.
#pragma once

namespace tables
{
bool GameIsUnpatched(); // Black Ops TU11 default.xex is loaded, with its original code
bool GameIsPatched();
bool GameHasStarted(); // it made its first memory pool
bool Apply(const void *scriptLoader, const void *errorText); // called instead of Scr_AddSourceBuffer, and to make Com_Error's text; changes nothing when any instruction is not the expected one
void Flush(const void *address, unsigned int size);

void ClearGame();
void ResetPhysics();
void ClearSnapshotCounters();
void CopyToJob();
} // namespace tables
