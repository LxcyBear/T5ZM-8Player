// The game's tables with room for 4 players: where the bigger ones are, and the code patches that make it use them.
#pragma once

namespace tables
{
bool GameIsUnpatched(); // Black Ops TU11 default.xex is loaded, with its original code
bool GameIsPatched();
bool Apply(const void *scriptLoader); // scriptLoader: called instead of Scr_AddSourceBuffer; changes nothing when any instruction is not the expected one
void Flush(const void *address, unsigned int size);

void ClearGame();
void ResetPhysics();
void ClearSnapshotCounters();
void CopyToJob();
} // namespace tables
