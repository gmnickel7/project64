#include "stdafx.h"

#include "NetplaySave.h"
#include <string.h>

namespace
{
uint32_t Word(const std::vector<uint8_t> & Image, size_t At)
{
    return (uint32_t)Image[At] | ((uint32_t)Image[At + 1] << 8) | ((uint32_t)Image[At + 2] << 16) | ((uint32_t)Image[At + 3] << 24);
}

void SetWord(std::vector<uint8_t> & Image, size_t At, uint32_t Value)
{
    Image[At] = (uint8_t)Value;
    Image[At + 1] = (uint8_t)(Value >> 8);
    Image[At + 2] = (uint8_t)(Value >> 16);
    Image[At + 3] = (uint8_t)(Value >> 24);
}
} // namespace

bool NetplaySave::PuzzleSlotInUse(const std::vector<uint8_t> & Image, int Slot)
{
    size_t Base = (size_t)Slot * PuzzleSlotSize;
    return Slot >= 0 && Slot < PuzzleSlots && Image.size() >= Base + PuzzleSlotSize && Word(Image, Base + PuzzleMagicAt) == 0xABCDEF00u;
}

void NetplaySave::PuzzleFreshUnlockedSave(std::vector<uint8_t> & Image)
{
    // Taken from the save the game itself writes to an erased chip (test PC,
    // 2026-12-13): slot 0, zero except for the values below; the rest of the
    // chip stays erased (0xFF).
    Image.assign(FlashSize, 0xFF);
    memset(Image.data(), 0, PuzzleDataSize);
    SetWord(Image, 0x00, 1); // save count
    SetWord(Image, 0x04, 0xB8);
    SetWord(Image, 0x08, 0x7BC);
    SetWord(Image, PuzzleMagicAt, 0xABCDEF00u);
    SetWord(Image, 0x1C, 0x36DC); // bytes of data
    Image[0x27] = 0x03;
    memset(&Image[0x2C], 0xFF, 4);
    Image[0x30] = 0x01;
    Image[0x34] = 0x02;
    memset(&Image[0x38], 0xFF, 32);
    static const uint8_t Names[8] = {0x15, 0x1C, 0x07, 0x18, 0x13, 0x1C, 0x05, 0x1C};
    memcpy(&Image[0x58], Names, sizeof(Names));
    Image[0x62] = 0x14;
    Image[0x63] = 0x1C;
    Image[0xBB] = 0x01;
    // Seven records of 0x7BC bytes
    static const uint8_t Threes[6] = {0x00, 0x02, 0x06, 0x08, 0x0A, 0x0E};
    for (int Record = 0; Record < 7; Record++)
    {
        size_t Base = 0x864 + (size_t)Record * 0x7BC;
        for (size_t i = 0; i < sizeof(Threes); i++)
        {
            Image[Base + Threes[i]] = 0x03;
        }
        if (Record < 6)
        {
            Image[Base + 0x13] = (uint8_t)(Record + 2);
        }
    }
    SetWord(Image, PuzzleSeenAt, 1);
    SetWord(Image, PuzzleUnlockAt, PuzzleUnlockAll);
}

bool NetplayPrepareSave(const std::string & RomInternalName, std::vector<uint8_t> & Image)
{
    std::string Name = RomInternalName;
    while (!Name.empty() && (Name[Name.size() - 1] == ' ' || Name[Name.size() - 1] == '\0'))
    {
        Name.erase(Name.size() - 1);
    }
    if (Name != "PUZZLE LEAGUE N64")
    {
        return false;
    }
    bool AnySlot = false, Changed = false;
    for (int Slot = 0; Slot < NetplaySave::PuzzleSlots; Slot++)
    {
        if (!NetplaySave::PuzzleSlotInUse(Image, Slot))
        {
            continue;
        }
        AnySlot = true;
        size_t Base = (size_t)Slot * NetplaySave::PuzzleSlotSize;
        if (Word(Image, Base + NetplaySave::PuzzleUnlockAt) != NetplaySave::PuzzleUnlockAll || Word(Image, Base + NetplaySave::PuzzleSeenAt) != 1)
        {
            SetWord(Image, Base + NetplaySave::PuzzleSeenAt, 1);
            SetWord(Image, Base + NetplaySave::PuzzleUnlockAt, NetplaySave::PuzzleUnlockAll);
            Changed = true;
        }
    }
    if (!AnySlot)
    {
        // No save, or not one the game would load: it would format the chip
        // on first boot and start locked
        NetplaySave::PuzzleFreshUnlockedSave(Image);
        Changed = true;
    }
    return Changed;
}
