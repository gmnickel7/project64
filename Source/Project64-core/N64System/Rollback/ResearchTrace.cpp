#include "stdafx.h"

#include "ResearchTrace.h"
#include <Common/path.h>
#include <Project64-core/N64System/Mips/MemoryVirtualMem.h>
#include <Project64-core/N64System/Mips/Register.h>
#include <Project64-core/N64System/SystemGlobals.h>
#include <Project64-core/Plugins/GFXPlugin.h>
#include <Project64-core/Plugins/Plugin.h>
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace ResearchTrace
{
bool ReadsOn = false;
uint32_t ReadLo = 0, ReadHi = 0;

static bool s_Inited = false;
static FILE * s_File = nullptr;
static uint32_t s_Vi = 0;
static bool s_Flash = false;
static uint32_t s_ShotEvery = 0;
struct POKE
{
    uint32_t Address;
    uint8_t Value;
    uint32_t FromVi;
};
static std::vector<POKE> s_Pokes;
struct SEEN
{
    uint32_t LastVi;
    uint32_t Count;
};
static std::map<uint64_t, SEEN> s_Seen; // (PC << 32) | address

static void Line(const char * Format, ...)
{
    if (s_File == nullptr)
    {
        CPath LogFile(g_Settings->LoadStringVal(Directory_Log).c_str(), "research-trace.txt");
        if (!LogFile.DirectoryExists())
        {
            LogFile.DirectoryCreate();
        }
        s_File = fopen(LogFile, "w");
        if (s_File == nullptr)
        {
            return;
        }
    }
    va_list Args;
    va_start(Args, Format);
    vfprintf(s_File, Format, Args);
    va_end(Args);
    fputc('\n', s_File);
}

void Init()
{
    if (s_Inited)
    {
        return;
    }
    s_Inited = true;
    const char * Reads = getenv("PJ64_TRACE_READS");
    if (Reads != nullptr && Reads[0] != '\0')
    {
        char * End = nullptr;
        ReadLo = (uint32_t)strtoul(Reads, &End, 16);
        ReadHi = (End != nullptr && *End == '-') ? (uint32_t)strtoul(End + 1, nullptr, 16) : ReadLo;
        ReadsOn = ReadHi >= ReadLo;
        Line("reads %08X-%08X (vi pc address size value count)", ReadLo, ReadHi);
    }
    const char * Flash = getenv("PJ64_TRACE_FLASH");
    s_Flash = Flash != nullptr && Flash[0] == '1';
    const char * Shots = getenv("PJ64_TRACE_SHOTS");
    s_ShotEvery = Shots != nullptr ? (uint32_t)strtoul(Shots, nullptr, 10) : 0;
    const char * Pokes = getenv("PJ64_TRACE_POKE");
    if (Pokes != nullptr)
    {
        std::string Text = Pokes;
        size_t Pos = 0;
        while (Pos < Text.size())
        {
            size_t Comma = Text.find(',', Pos);
            std::string Item = Text.substr(Pos, Comma == std::string::npos ? std::string::npos : Comma - Pos);
            POKE Poke = {0, 0, 0};
            unsigned A = 0, V = 0, From = 0;
            int Got = sscanf(Item.c_str(), "%x:%x@%u", &A, &V, &From);
            if (Got >= 2)
            {
                Poke.Address = A & 0x1FFFFFFF;
                Poke.Value = (uint8_t)V;
                Poke.FromVi = Got >= 3 ? From : 0;
                s_Pokes.push_back(Poke);
                Line("poke %08X=%02X from vi %u", Poke.Address, Poke.Value, Poke.FromVi);
            }
            if (Comma == std::string::npos)
            {
                break;
            }
            Pos = Comma + 1;
        }
    }
    if (s_File != nullptr)
    {
        fflush(s_File);
    }
}

void OnRead(uint64_t VAddr, uint32_t Size, uint64_t Value)
{
    uint32_t V32 = (uint32_t)VAddr;
    if ((uint64_t)(int32_t)V32 != VAddr || (V32 & 0xC0000000) != 0x80000000)
    {
        return; // only KSEG0/KSEG1 map straight to physical
    }
    uint32_t PAddr = V32 & 0x1FFFFFFF;
    if (PAddr + Size - 1 < ReadLo || PAddr > ReadHi)
    {
        return;
    }
    uint32_t Pc = (uint32_t)g_Reg->m_PROGRAM_COUNTER;
    uint64_t Key = ((uint64_t)Pc << 32) | PAddr;
    std::map<uint64_t, SEEN>::iterator Found = s_Seen.find(Key);
    if (Found == s_Seen.end())
    {
        SEEN First = {s_Vi, 1};
        s_Seen[Key] = First;
        Line("%u %08X %08X %u %llX first", s_Vi, Pc, PAddr, Size, (unsigned long long)Value);
        return;
    }
    Found->second.Count++;
    // A read again after a quiet spell (a menu opening) is logged too
    if (s_Vi - Found->second.LastVi > 120)
    {
        Line("%u %08X %08X %u %llX again %u", s_Vi, Pc, PAddr, Size, (unsigned long long)Value, Found->second.Count);
    }
    Found->second.LastVi = s_Vi;
}

void OnFlashRead(uint32_t FlashOffset, uint32_t RdramAddress, uint32_t Length)
{
    if (!s_Flash)
    {
        return;
    }
    Line("%u flash %05X len %X -> rdram %08X", s_Vi, FlashOffset, Length, RdramAddress & 0x1FFFFFFF);
}

void OnVi()
{
    s_Vi++;
    if (!s_Pokes.empty() && g_MMU != nullptr)
    {
        uint8_t * Rdram = g_MMU->Rdram();
        for (size_t i = 0; i < s_Pokes.size(); i++)
        {
            if (s_Vi >= s_Pokes[i].FromVi && s_Pokes[i].Address < 0x800000)
            {
                Rdram[s_Pokes[i].Address ^ 3] = s_Pokes[i].Value;
            }
        }
    }
    if (s_ShotEvery != 0 && (s_Vi % s_ShotEvery) == 0 && g_Plugins != nullptr && g_Plugins->Gfx() != nullptr && g_Plugins->Gfx()->CaptureScreen != nullptr)
    {
        CPath Dir(g_Settings->LoadStringVal(Directory_Log).c_str(), "");
        Dir.AppendDirectory(stdstr_f("shots-%06u", s_Vi).c_str());
        Dir.DirectoryCreate();
        g_Plugins->Gfx()->CaptureScreen(Dir.GetDriveDirectory().c_str());
        Line("%u shot %s", s_Vi, Dir.GetDriveDirectory().c_str());
    }
    if (s_File != nullptr && (s_Vi % 60) == 0)
    {
        fflush(s_File);
    }
}
} // namespace ResearchTrace
