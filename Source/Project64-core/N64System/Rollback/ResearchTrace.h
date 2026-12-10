#pragma once
#include <stdint.h>

// Research switches for finding where a game keeps a value (offline runs
// only, all off unless the environment sets them):
//
//   PJ64_TRACE_READS=lo-hi   log CPU loads from physical RDRAM lo..hi (hex);
//                            interpreter only (the recompiler inlines loads)
//   PJ64_TRACE_FLASH=1       log FlashRAM reads into RDRAM (where the save lands)
//   PJ64_TRACE_SHOTS=n       screenshot every n VIs into Screenshots\
//   PJ64_TRACE_POKE=a:v,...  write byte v at physical address a every VI
//                            (hex; "a:v@vi" starts at that VI)
//
// Output: Logs\research-trace.txt
namespace ResearchTrace
{
extern bool ReadsOn;
extern uint32_t ReadLo, ReadHi;

void Init();
void OnRead(uint64_t VAddr, uint32_t Size, uint64_t Value);
void OnFlashRead(uint32_t FlashOffset, uint32_t RdramAddress, uint32_t Length);
void OnVi();

inline void Read(uint64_t VAddr, uint32_t Size, uint64_t Value)
{
    if (ReadsOn)
    {
        OnRead(VAddr, Size, Value);
    }
}
} // namespace ResearchTrace
