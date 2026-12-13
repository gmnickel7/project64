#include "stdafx.h"

#include "NetplayRamPatch.h"

namespace
{
// Pokemon Puzzle League (U): the 2P trainer and Pokemon screens take the
// game's own trainers 15 and 16 as well. Source: RamPatch/PuzzleLeagueTrainers.s
#include "RamPatch/PuzzleLeagueTrainers.inc"

const NetplayRamPatch::Patch PuzzleLeagueTrainers = {
    PuzzleLeagueTrainersWords,
    sizeof(PuzzleLeagueTrainersWords) / sizeof(PuzzleLeagueTrainersWords[0]),
    PuzzleLeagueTrainersStockHash,
    {0x800BE658, 0x800CED70}, // __osPiDevMgr.cmdQueue, set by osCreatePiManager
};
} // namespace

namespace NetplayRamPatch
{
uint64_t HashStart()
{
    return 0xCBF29CE484222325ULL;
}

uint64_t HashWord(uint64_t Hash, uint32_t Value)
{
    for (int Shift = 24; Shift >= 0; Shift -= 8)
    {
        Hash = (Hash ^ ((Value >> Shift) & 0xFF)) * 0x100000001B3ULL;
    }
    return Hash;
}

Result Apply(const Patch & Patch, ReadWord Read, WriteWord Write, void * Context)
{
    if (Patch.Words == nullptr || Patch.Count == 0 || Read == nullptr || Write == nullptr)
    {
        return Result_NotReady;
    }
    uint32_t Value = 0;
    if (!Read(Context, Patch.Words[0].Address, Value))
    {
        return Result_NotReady;
    }
    if (Value == Patch.Words[0].Value)
    {
        return Result_Present;
    }
    if (!Read(Context, Patch.Started.Address, Value) || Value != Patch.Started.Value)
    {
        return Result_NotReady;
    }
    uint64_t Hash = HashStart();
    for (size_t i = 0; i < Patch.Count; i++)
    {
        if (!Read(Context, Patch.Words[i].Address, Value))
        {
            return Result_NotReady;
        }
        Hash = HashWord(Hash, Value);
    }
    if (Hash != Patch.StockHash)
    {
        return Result_NotReady;
    }
    // Words[0] goes in last: if a write fails part-way, the next call does
    // not take the patch for present
    for (size_t i = Patch.Count; i-- > 0;)
    {
        if (!Write(Context, Patch.Words[i].Address, Patch.Words[i].Value))
        {
            return Result_NotReady;
        }
    }
    return Result_Applied;
}

const Patch * ForGame(const std::string & RomInternalName)
{
    size_t Length = RomInternalName.size();
    while (Length > 0 && RomInternalName[Length - 1] == ' ')
    {
        Length--;
    }
    if (RomInternalName.compare(0, Length, "PUZZLE LEAGUE N64") == 0 && Length == 17)
    {
        return &PuzzleLeagueTrainers;
    }
    return nullptr;
}
} // namespace NetplayRamPatch
