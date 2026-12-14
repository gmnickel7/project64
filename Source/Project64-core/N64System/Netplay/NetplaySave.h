#pragma once
#include <stdint.h>
#include <string>
#include <vector>

// What netplay does to the host's save before both players start from it.
//
// Pokemon Puzzle League ("PUZZLE LEAGUE N64") hides five trainers on the
// 2P trainer screen until they are unlocked. Netplay always starts with
// everything unlocked, whatever save the host has (decided 2026-12-13):
// every save slot in the image gets its unlock flags set, and a host without
// a usable save gets the game's own freshly formatted save with them set.
// Only the copy in memory changes; the host's file is never written.
//
// Image is the FlashRAM image as Project64 keeps it (the .fla file's bytes:
// every 32-bit word in the PC's byte order). Returns true if it was changed.
// Other games: the image is left alone.
bool NetplayPrepareSave(const std::string & RomInternalName, std::vector<uint8_t> & Image);

namespace NetplaySave
{
enum
{
    FlashSize = 0x20000,
    // Pokemon Puzzle League: eight save slots; the game writes the next slot
    // each time it saves and loads the one with the highest count
    PuzzleSlotSize = 0x4000,
    PuzzleSlots = 8,
    PuzzleDataSize = 0x3700, // what the game writes of a slot (0x36DC, in 128-byte blocks)
    PuzzleMagicAt = 0x10,    // 0xABCDEF00
    PuzzleSeenAt = 0x0C,     // 1 once the game has saved an unlock
    PuzzleUnlockAt = 0x14,   // 8: the five hidden trainers are there
    PuzzleUnlockAll = 8,
};

// True if the slot at Slot * PuzzleSlotSize holds a save (its magic is there)
bool PuzzleSlotInUse(const std::vector<uint8_t> & Image, int Slot);
// The save the game writes to an empty chip on first boot, with the unlock set
void PuzzleFreshUnlockedSave(std::vector<uint8_t> & Image);
} // namespace NetplaySave
