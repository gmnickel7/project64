#include "stdafx.h"

#include <Project64-core/N64System/N64System.h>
#include <Project64-core/N64System/Rollback/RollbackProfile.h>
#include <Project64-core/N64System/Rollback/RollbackSyncTest.h>
#include <Project64-core/N64System/Rollback/StateStream.h>
#include <Project64-core/N64System/SystemGlobals.h>
#include <Project64-core/Plugin.h>
#include <chrono>
#include <stdlib.h>

// In-memory machine snapshots for rollback netplay (prototype).
//
// Differences from CN64System::SaveState / LoadState:
//  - Writes into a reusable std::vector, never a file or zip.
//  - Does not call Reset(), so plugins are not closed and reopened, and the
//    recompiler cache stays warm. Only RDRAM pages whose bytes differ from the
//    live machine are copied back and have their compiled code invalidated.
//  - Carries state the .pj format leaves out: CPU pipeline/delay-slot state,
//    LL bit, CP0/CP2 latches, interrupt mirrors, the COP0 random generator,
//    latched controller buttons, data/instruction cache lines, AI and VI
//    internal counters and the FlashRAM command state.
//
// Not covered yet (see docs/rollback-prototype.md):
//  - FlashRAM / SRAM / EEPROM / mempak contents (still file-backed)
//  - Transfer Pak / Game Boy cart state (MBC banks, cart RAM, RTC)
//  - Anything held inside the RSP, video and audio plugins

static const uint32_t RollbackStateMagic = 0x31304252; // 'RB01'
static const uint32_t RollbackPageSize = 0x1000;
const char * const RollbackIgnoredSection = "audio-plugin";
const char * const RollbackButtonsSection = "buttons";

#define ROLLBACK_SECTION_MARK(name)                       \
    if (Sections != nullptr)                              \
    {                                                     \
        ROLLBACK_SECTION Section = {name, Buffer.size()}; \
        Sections->push_back(Section);                     \
    }

bool CN64System::SaveStateToBuffer(std::vector<uint8_t> & Buffer, ROLLBACK_SECTIONS * Sections)
{
    if (Sections != nullptr)
    {
        Sections->clear();
    }
    CStateWriter State(Buffer);
    uint32_t RdramSize = m_MMU_VM.RdramSize();

    ROLLBACK_SECTION_MARK("header");
    State.Value(RollbackStateMagic);
    State.Value(RdramSize);

    ROLLBACK_SECTION_MARK("cpu");
    State.Value(m_Reg.m_PROGRAM_COUNTER);
    State.Write(m_Reg.m_GPR, sizeof(m_Reg.m_GPR));
    State.Write(m_Reg.m_FPR, sizeof(m_Reg.m_FPR));
    State.Write(m_Reg.m_CP0, sizeof(m_Reg.m_CP0));
    State.Write(m_Reg.m_FPCR, sizeof(m_Reg.m_FPCR));
    State.Value(m_Reg.m_HI);
    State.Value(m_Reg.m_LO);
    State.Value(m_Reg.m_LLBit);
    State.Value(m_Reg.m_CP0Latch);
    State.Value(m_Reg.m_CP2Latch);
    State.Value(m_PipelineStage);
    State.Value(m_JumpToLocation);
    State.Value(m_JumpDelayLocation);
    State.Value(m_TLBLoadAddress);
    State.Value(m_TLBStoreAddress);
    uint32_t RandomState = m_Random.get_state();
    State.Value(RandomState);

    // The pads latched for this VI. Netplay leaves them out of its state hash:
    // a wrong guess the game never read doesn't change the game.
    ROLLBACK_SECTION_MARK(RollbackButtonsSection);
    State.Write(m_Buttons, sizeof(m_Buttons));

    ROLLBACK_SECTION_MARK("mmio-regs");
    State.Write(m_Reg.m_RDRAM_Registers, sizeof(m_Reg.m_RDRAM_Registers));
    State.Write(m_Reg.m_SigProcessor_Interface, sizeof(m_Reg.m_SigProcessor_Interface));
    State.Write(m_Reg.m_Display_ControlReg, sizeof(m_Reg.m_Display_ControlReg));
    State.Write(m_Reg.m_Mips_Interface, sizeof(m_Reg.m_Mips_Interface));
    State.Write(m_Reg.m_Video_Interface, sizeof(m_Reg.m_Video_Interface));
    // AI_STATUS_REG (index 3) and m_AudioIntrReg are written by the audio plugin's own
    // thread. With fixed audio the emulated machine never reads them, so they live in
    // the "audio-plugin" section below, which the sync test does not compare.
    uint32_t AudioInterface[6];
    memcpy(AudioInterface, m_Reg.m_Audio_Interface, sizeof(AudioInterface));
    if (g_GameSettings.fixedAudio)
    {
        AudioInterface[3] = 0;
    }
    State.Write(AudioInterface, sizeof(AudioInterface));
    State.Write(m_Reg.m_Peripheral_Interface, sizeof(m_Reg.m_Peripheral_Interface));
    State.Write(m_Reg.m_RDRAM_Interface, sizeof(m_Reg.m_RDRAM_Interface));
    State.Write(m_Reg.m_SerialInterface, sizeof(m_Reg.m_SerialInterface));
    State.Write(m_Reg.m_DiskInterface, sizeof(m_Reg.m_DiskInterface));
    uint32_t AudioIntrReg = g_GameSettings.fixedAudio ? 0 : m_Reg.m_AudioIntrReg;
    State.Value(AudioIntrReg);
    State.Value(m_Reg.m_GfxIntrReg);
    State.Value(m_Reg.m_RspIntrReg);

    ROLLBACK_SECTION_MARK("tlb");
    State.Write(&m_TLB.TlbEntry(0), sizeof(TLB_ENTRY) * 32);

    ROLLBACK_SECTION_MARK("timers");
    m_SystemTimer.SaveData(State);

    ROLLBACK_SECTION_MARK("mmu-hidden");
    m_MMU_VM.SaveRollbackState(State);

    ROLLBACK_SECTION_MARK("pif-ram");
    State.Write(m_MMU_VM.PifRam().PifRam(), 0x40);

    ROLLBACK_SECTION_MARK("rsp-mem");
    State.Write(m_MMU_VM.Dmem(), 0x1000);
    State.Write(m_MMU_VM.Imem(), 0x1000);

    ROLLBACK_SECTION_MARK(RollbackIgnoredSection);
    State.Value(m_Reg.AI_STATUS_REG);
    State.Value(m_Reg.m_AudioIntrReg);

    // RDRAM goes last so the loader can diff it in place, page by page
    ROLLBACK_SECTION_MARK("rdram");
    State.Write(m_MMU_VM.Rdram(), RdramSize);

    ROLLBACK_SECTION_MARK("end");
    return true;
}

bool CN64System::LoadStateFromBuffer(const std::vector<uint8_t> & Buffer, uint32_t * DirtyPages, uint32_t * CodePages)
{
    CStateReader State(Buffer.data(), Buffer.size());

    uint32_t Magic = 0, RdramSize = 0;
    State.Value(Magic);
    State.Value(RdramSize);
    if (Magic != RollbackStateMagic || RdramSize != m_MMU_VM.RdramSize())
    {
        return false;
    }

    const uint32_t old_status = m_Reg.VI_STATUS_REG;
    const uint32_t old_width = m_Reg.VI_WIDTH_REG;
    const uint32_t old_dacrate = m_Reg.AI_DACRATE_REG;
    const uint32_t old_fr = m_Reg.STATUS_REGISTER.FR;

    State.Value(m_Reg.m_PROGRAM_COUNTER);
    State.Read(m_Reg.m_GPR, sizeof(m_Reg.m_GPR));
    State.Read(m_Reg.m_FPR, sizeof(m_Reg.m_FPR));
    State.Read(m_Reg.m_CP0, sizeof(m_Reg.m_CP0));
    State.Read(m_Reg.m_FPCR, sizeof(m_Reg.m_FPCR));
    State.Value(m_Reg.m_HI);
    State.Value(m_Reg.m_LO);
    State.Value(m_Reg.m_LLBit);
    State.Value(m_Reg.m_CP0Latch);
    State.Value(m_Reg.m_CP2Latch);
    State.Value(m_PipelineStage);
    State.Value(m_JumpToLocation);
    State.Value(m_JumpDelayLocation);
    State.Value(m_TLBLoadAddress);
    State.Value(m_TLBStoreAddress);
    uint32_t RandomState = 0;
    State.Value(RandomState);
    m_Random.set_state(RandomState);
    State.Read(m_Buttons, sizeof(m_Buttons));

    State.Read(m_Reg.m_RDRAM_Registers, sizeof(m_Reg.m_RDRAM_Registers));
    State.Read(m_Reg.m_SigProcessor_Interface, sizeof(m_Reg.m_SigProcessor_Interface));
    State.Read(m_Reg.m_Display_ControlReg, sizeof(m_Reg.m_Display_ControlReg));
    State.Read(m_Reg.m_Mips_Interface, sizeof(m_Reg.m_Mips_Interface));
    State.Read(m_Reg.m_Video_Interface, sizeof(m_Reg.m_Video_Interface));
    State.Read(m_Reg.m_Audio_Interface, sizeof(m_Reg.m_Audio_Interface));
    State.Read(m_Reg.m_Peripheral_Interface, sizeof(m_Reg.m_Peripheral_Interface));
    State.Read(m_Reg.m_RDRAM_Interface, sizeof(m_Reg.m_RDRAM_Interface));
    State.Read(m_Reg.m_SerialInterface, sizeof(m_Reg.m_SerialInterface));
    State.Read(m_Reg.m_DiskInterface, sizeof(m_Reg.m_DiskInterface));
    State.Value(m_Reg.m_AudioIntrReg);
    State.Value(m_Reg.m_GfxIntrReg);
    State.Value(m_Reg.m_RspIntrReg);

    State.Read((void *)&m_TLB.TlbEntry(0), sizeof(TLB_ENTRY) * 32);
    m_SystemTimer.LoadData(State);
    m_MMU_VM.LoadRollbackState(State);
    State.Read(m_MMU_VM.PifRam().PifRam(), 0x40);
    State.Read(m_MMU_VM.Dmem(), 0x1000);
    State.Read(m_MMU_VM.Imem(), 0x1000);
    // Audio-plugin owned values (see SaveStateToBuffer)
    State.Value(m_Reg.AI_STATUS_REG);
    State.Value(m_Reg.m_AudioIntrReg);

    // RDRAM: copy back only pages that changed since the snapshot, and drop any
    // compiled code in those pages. A full memcpy + ResetRecompCode would force
    // the recompiler to rebuild every block after each rollback. Pages with no
    // compiled code are left alone: clearing one would still unlink every
    // block-to-block jump the recompiler has patched, slowing the replay down.
    const uint8_t * SavedRdram = State.Skip(RdramSize);
    if (State.Overrun() || SavedRdram == nullptr)
    {
        return false;
    }
    uint8_t * LiveRdram = m_MMU_VM.Rdram();
    static const bool AlwaysClear = getenv("PJ64_ROLLBACK_ALWAYS_CLEAR") != nullptr; // A/B timing only
    uint32_t Dirty = 0, Code = 0;
    for (uint32_t Offset = 0; Offset < RdramSize; Offset += RollbackPageSize)
    {
        if (memcmp(LiveRdram + Offset, SavedRdram + Offset, RollbackPageSize) == 0)
        {
            continue;
        }
        memcpy(LiveRdram + Offset, SavedRdram + Offset, RollbackPageSize);
        if (m_Recomp != nullptr && (AlwaysClear || m_Recomp->HasCompiledCode_Phys(Offset, RollbackPageSize)))
        {
            m_Recomp->ClearRecompCode_Phys(Offset, RollbackPageSize, CRecompiler::Remove_DMA);
            Code += 1;
        }
        Dirty += 1;
    }
    if (DirtyPages != nullptr)
    {
        *DirtyPages = Dirty;
    }
    if (CodePages != nullptr)
    {
        *CodePages = Code;
    }

    // Same fix-ups LoadState performs after reading a .pj file
    if (old_status != m_Reg.VI_STATUS_REG)
    {
        m_Plugins->Gfx()->ViStatusChanged();
    }
    if (old_width != m_Reg.VI_WIDTH_REG)
    {
        m_Plugins->Gfx()->ViWidthChanged();
    }
    if (old_dacrate != m_Reg.AI_DACRATE_REG)
    {
        m_Plugins->Audio()->DacrateChanged(g_GameSettings.systemType);
    }
    m_Reg.FixFpuLocations();
    m_TLB.Reset(false);
    if (m_Recomp != nullptr)
    {
        if (old_fr != m_Reg.STATUS_REGISTER.FR)
        {
            m_Recomp->ResetRecompCode(true);
        }
        if (g_GameSettings.fastSP)
        {
            m_Recomp->ResetMemoryStackPos();
        }
    }
    return true;
}

bool CN64System::IsRollbackResimulating() const
{
    return m_RollbackTest != nullptr && m_RollbackTest->IsResimulating();
}

bool CN64System::IsNetplayActive() const
{
    return m_RollbackTest != nullptr && m_RollbackTest->PacesFrames();
}

RollbackProfile g_RollbackResimProfile = {};
RollbackProfile g_RollbackLiveProfile = {};

double RollbackNowUs()
{
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void CN64System::RollbackFrameEvent()
{
    if (m_RollbackTest != nullptr)
    {
        m_RollbackTest->OnSafePoint();
    }
}
