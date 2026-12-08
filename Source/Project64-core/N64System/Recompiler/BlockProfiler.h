#pragma once
// Where the recompiled CPU spends its time, for finding what makes a replayed
// VI cost about 2.6 ms in Pokemon Stadium 2. Off unless the environment
// variable PJ64_PROFILE_BLOCKS names a file; then every block run from the
// dispatcher is timed with the CPU's cycle counter, time spent handling timer
// events (VI, RSP tasks, plugins, rollback) is counted separately, and the
// file gets the 80 most expensive entry addresses when emulation ends.
// "<file>.code.txt" gets the RDRAM words around the top 20, so the hot loops
// can be disassembled on the same PC (game code: never upload it).
#include <algorithm>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <unordered_map>
#include <vector>
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#define PJ64_PROFILE_RDTSC
#elif defined(__x86_64__) || defined(__i386__)
#include <x86intrin.h>
#define PJ64_PROFILE_RDTSC
#else
#include <chrono>
#endif

class CBlockProfiler
{
public:
    static bool Enabled()
    {
        static int State = -1;
        if (State < 0)
        {
            const char * Path = getenv("PJ64_PROFILE_BLOCKS");
            State = Path != nullptr && Path[0] != '\0' ? 1 : 0;
        }
        return State == 1;
    }
    static uint64_t Now()
    {
#ifdef PJ64_PROFILE_RDTSC
        return __rdtsc();
#else
        return (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
#endif
    }
    // Cycles spent inside timer events so far
    static uint64_t & EventCycles()
    {
        static uint64_t Cycles = 0;
        return Cycles;
    }
    static uint64_t & EventCount()
    {
        static uint64_t Count = 0;
        return Count;
    }
    static void AddBlock(uint32_t PhysicalAddr, uint32_t VirtualAddr, uint64_t Cycles)
    {
        ENTRY & Entry = Entries()[PhysicalAddr];
        Entry.Virtual = VirtualAddr;
        Entry.Cycles += Cycles;
        Entry.Calls += 1;
    }
    static void Dump(const uint8_t * Rdram, uint32_t RdramSize)
    {
        const char * Path = getenv("PJ64_PROFILE_BLOCKS");
        if (Path == nullptr || Entries().empty())
        {
            return;
        }
        FILE * File = fopen(Path, "w");
        if (File == nullptr)
        {
            return;
        }
        std::vector<std::pair<uint64_t, uint32_t>> Sorted;
        uint64_t Total = 0, Calls = 0;
        for (std::unordered_map<uint32_t, ENTRY>::const_iterator i = Entries().begin(); i != Entries().end(); i++)
        {
            Sorted.push_back(std::make_pair(i->second.Cycles, i->first));
            Total += i->second.Cycles;
            Calls += i->second.Calls;
        }
        std::sort(Sorted.rbegin(), Sorted.rend());
        fprintf(File, "summary,block cycles %llu,block calls %llu,event cycles %llu,events %llu,blocks %u\n", (unsigned long long)Total,
                (unsigned long long)Calls, (unsigned long long)EventCycles(), (unsigned long long)EventCount(), (unsigned)Sorted.size());
        fprintf(File, "paddr,vaddr,percent of block cycles,cycles,calls,cycles per call\n");
        for (size_t i = 0; i < Sorted.size() && i < 80; i++)
        {
            const ENTRY & Entry = Entries()[Sorted[i].second];
            fprintf(File, "%08X,%08X,%.2f,%llu,%llu,%llu\n", Sorted[i].second, Entry.Virtual, Total > 0 ? 100.0 * Entry.Cycles / Total : 0.0,
                    (unsigned long long)Entry.Cycles, (unsigned long long)Entry.Calls, (unsigned long long)(Entry.Calls > 0 ? Entry.Cycles / Entry.Calls : 0));
        }
        fclose(File);

        std::string CodePath = std::string(Path) + ".code.txt";
        File = Rdram != nullptr ? fopen(CodePath.c_str(), "w") : nullptr;
        if (File == nullptr)
        {
            return;
        }
        for (size_t i = 0; i < Sorted.size() && i < 20; i++)
        {
            uint32_t Start = Sorted[i].second >= 0x40 ? Sorted[i].second - 0x40 : 0;
            fprintf(File, "block %08X (vaddr %08X), words from %08X:\n", Sorted[i].second, Entries()[Sorted[i].second].Virtual, Start);
            for (uint32_t Addr = Start; Addr < Start + 0x140 && Addr + 4 <= RdramSize; Addr += 4)
            {
                // RDRAM is stored as host-order 32-bit words
                uint32_t Word = *(const uint32_t *)(Rdram + Addr);
                fprintf(File, "%08X: %08X\n", Addr, Word);
            }
        }
        fclose(File);
    }

private:
    struct ENTRY
    {
        uint32_t Virtual = 0;
        uint64_t Cycles = 0;
        uint64_t Calls = 0;
    };
    static std::unordered_map<uint32_t, ENTRY> & Entries()
    {
        static std::unordered_map<uint32_t, ENTRY> Map;
        return Map;
    }
};

// Counts a timer event's time as event time, not block time
class CBlockProfilerEventScope
{
public:
    CBlockProfilerEventScope() :
        m_Start(CBlockProfiler::Enabled() ? CBlockProfiler::Now() : 0)
    {
    }
    ~CBlockProfilerEventScope()
    {
        if (m_Start != 0)
        {
            CBlockProfiler::EventCycles() += CBlockProfiler::Now() - m_Start;
            CBlockProfiler::EventCount() += 1;
        }
    }

private:
    uint64_t m_Start;
};
