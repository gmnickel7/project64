#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

// Per-game changes to the running game's memory.
//
// A patch is a list of 32-bit words to write into RDRAM. It goes in once,
// as soon as every word it replaces holds the game's stock value (checked
// with one hash over all of them), so it can only land on the exact game
// build it was written for, and only after the game has loaded that code.
// The ROM file is never touched.
//
// It also waits for the game to be running (Patch::Started). The boot code
// copies the game's first megabyte into RDRAM and then checksums it over
// the next VIs; a patch that went in between the two would fail that check
// and the game would never start.
//
// Why this is safe for rollback netplay: the check and the write happen at
// the same emulated moment on every player's PC (they depend on nothing
// but RDRAM), and from then on the patch is ordinary game memory: it is
// part of every snapshot, every state hash and every state sent to a
// rejoining player. Loading an older snapshot from before the patch just
// makes it go in again at the same point of the replay.
namespace NetplayRamPatch
{
struct Word
{
    uint32_t Address; // KSEG0 address, a multiple of 4
    uint32_t Value;
};

struct Patch
{
    const Word * Words; // Words[0] is looked at first to see if the patch is in
    size_t Count;
    uint64_t StockHash; // HashWords over the stock values of all Words, in order
    Word Started;       // a word the game itself sets to this value once it is running
};

typedef bool (*ReadWord)(void * Context, uint32_t Address, uint32_t & Value);
typedef bool (*WriteWord)(void * Context, uint32_t Address, uint32_t Value);

enum Result
{
    Result_NotReady, // the game's stock words are not (all) there; nothing written
    Result_Applied,  // written just now
    Result_Present,  // already in
};

// FNV-1a over the words' big-endian bytes
uint64_t HashStart();
uint64_t HashWord(uint64_t Hash, uint32_t Value);

Result Apply(const Patch & Patch, ReadWord Read, WriteWord Write, void * Context);

// The patch for a game, by the internal name in its ROM header (trailing
// spaces ignored), or nullptr if the game has none
const Patch * ForGame(const std::string & RomInternalName);
} // namespace NetplayRamPatch
