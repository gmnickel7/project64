#include "stdafx.h"

#include <Common/MemoryManagement.h>
#include <Project64-core/N64System/N64System.h>
#include <Project64-core/N64System/Rollback/RollbackProfile.h>
#include <Project64-core/N64System/Rollback/RollbackSyncTest.h>
#include <Project64-core/N64System/Rollback/StateStream.h>
#include <Project64-core/N64System/SystemGlobals.h>
#include <Project64-core/Plugin.h>
#include <algorithm>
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
//  - Anything held inside the video and audio plugins (the RSP plugin's
//    registers are carried, its compiled code is not)

static const uint32_t RollbackStateMagic = 0x31304252; // 'RB01'
static const uint32_t RollbackPageSize = 0x1000;
const char * const RollbackIgnoredSection = "audio-plugin";
const char * const RollbackButtonsSection = "buttons";

#define ROLLBACK_SECTION_MARK(name)                       \
    if (Sections != nullptr)                              \
    {                                                     \
        ROLLBACK_SECTION Section = {name, Header.size()}; \
        Sections->push_back(Section);                     \
    }

// Write-watch generations kept for reusing snapshot buffers. A buffer whose
// RDRAM image is older than this is rewritten in full.
static const uint64_t RdramHistory = 128;

// Records which RDRAM pages were written since the previous snapshot as the
// new generation's bit set. False when the OS can't tell (then every
// snapshot copies all of RDRAM).
bool CN64System::NoteRdramWrites(uint64_t Generation)
{
    uint32_t RdramSize = m_MMU_VM.RdramSize();
    size_t PageCount = RdramSize / RollbackPageSize;
    if (m_RdramWatch == 0 && getenv("PJ64_ROLLBACK_FULL_SNAPSHOT") != nullptr)
    {
        m_RdramWatch = -1; // A/B timing: always copy all of RDRAM
    }
    if (m_RdramWatch < 0)
    {
        return false;
    }
    bool Fresh = false;
    if (m_WrittenPages.size() != PageCount)
    {
        m_WrittenPages.resize(PageCount);
        m_RdramWritten.assign(RdramHistory, std::vector<uint64_t>((PageCount + 63) / 64));
        Fresh = true;
    }
    size_t Count = PageCount, PageSize = 0;
    uint8_t * Rdram = m_MMU_VM.Rdram();
    if (!TakeWrittenPages(Rdram, RdramSize, m_WrittenPages.data(), Count, PageSize) || (Count > 0 && PageSize != RollbackPageSize))
    {
        m_RdramWatch = -1;
        return false;
    }
    std::vector<uint64_t> & Bits = m_RdramWritten[Generation % RdramHistory];
    std::fill(Bits.begin(), Bits.end(), 0);
    for (size_t i = 0; i < Count; i++)
    {
        size_t Page = (size_t)((uint8_t *)m_WrittenPages[i] - Rdram) / RollbackPageSize;
        if (Page < PageCount)
        {
            Bits[Page / 64] |= (uint64_t)1 << (Page % 64);
        }
    }
    // The first call only starts the tracking: writes before it are unknown
    bool Known = m_RdramWatch > 0 && !Fresh;
    m_RdramWatch = 1;
    return Known;
}

bool CN64System::SaveStateToBuffer(std::vector<uint8_t> & Buffer, ROLLBACK_SECTIONS * Sections)
{
    if (Sections != nullptr)
    {
        Sections->clear();
    }
    // Everything but RDRAM goes into m_RollbackHeader first (small)
    std::vector<uint8_t> & Header = m_RollbackHeader;
    CStateWriter State(Header);
    uint32_t RdramSize = m_MMU_VM.RdramSize();
    uint64_t Generation = ++m_RdramGeneration;
    // Generations before this one can't be trusted for a partial copy
    uint64_t FirstTracked = NoteRdramWrites(Generation) ? m_RdramTrackedFrom : (m_RdramTrackedFrom = Generation + 1);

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
    // The RSP plugin's own registers. A task can read what the one before
    // left in them (Minigame Master 64's picture decoder does), so they go
    // back with every load, and a machine taking over a running game gets
    // them too. Kept out of the compared part: they hold whatever dead
    // values the plugin's code paths left, which the game's memory (compared
    // in full) shows soon enough if they ever mattered.
    uint8_t RspState[CRSP_Plugin::RollbackStateSize];
    m_Plugins->RSP()->SaveRollbackState(RspState);
    State.Write(RspState, sizeof(RspState));
    State.Value(m_Reg.AI_STATUS_REG);
    State.Value(m_Reg.m_AudioIntrReg);
    // Which RDRAM image this buffer holds (differs between players, so it
    // sits in the ignored section). Must stay the last value before RDRAM.
    State.Value(Generation);

    // RDRAM goes last so the loader can diff it in place, page by page
    ROLLBACK_SECTION_MARK("rdram");
    size_t HeaderSize = Header.size();
    const uint8_t * Rdram = m_MMU_VM.Rdram();

    // Reuse the RDRAM image already in the buffer when its generation is
    // known: copy only the pages written since then
    bool Partial = false;
    if (m_RdramWatch > 0 && Buffer.size() == HeaderSize + RdramSize && memcmp(Buffer.data(), Header.data(), 8) == 0)
    {
        uint64_t Old = 0;
        memcpy(&Old, Buffer.data() + HeaderSize - sizeof(Old), sizeof(Old));
        if (Old >= FirstTracked - 1 && Old != 0 && Old < Generation && Generation - Old < RdramHistory)
        {
            std::vector<uint64_t> & Union = m_RdramUnion;
            Union.assign(m_RdramWritten[0].size(), 0);
            for (uint64_t g = Old + 1; g <= Generation; g++)
            {
                const std::vector<uint64_t> & Bits = m_RdramWritten[g % RdramHistory];
                for (size_t w = 0; w < Union.size(); w++)
                {
                    Union[w] |= Bits[w];
                }
            }
            uint8_t * Image = Buffer.data() + HeaderSize;
            for (size_t w = 0; w < Union.size(); w++)
            {
                uint64_t Word = Union[w];
                while (Word != 0)
                {
                    uint32_t Bit = 0;
                    while ((Word & ((uint64_t)1 << Bit)) == 0)
                    {
                        Bit++;
                    }
                    Word &= ~((uint64_t)1 << Bit);
                    size_t Offset = (w * 64 + Bit) * RollbackPageSize;
                    memcpy(Image + Offset, Rdram + Offset, RollbackPageSize);
                }
            }
            memcpy(Buffer.data(), Header.data(), HeaderSize);
            Partial = true;
        }
    }
    if (!Partial)
    {
        Buffer.resize(HeaderSize + RdramSize);
        memcpy(Buffer.data(), Header.data(), HeaderSize);
        memcpy(Buffer.data() + HeaderSize, Rdram, RdramSize);
    }

    if (Sections != nullptr)
    {
        ROLLBACK_SECTION Section = {"end", HeaderSize + RdramSize};
        Sections->push_back(Section);
    }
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
    // Plugin owned values (see SaveStateToBuffer)
    uint8_t RspState[CRSP_Plugin::RollbackStateSize];
    State.Read(RspState, sizeof(RspState));
    State.Value(m_Reg.AI_STATUS_REG);
    State.Value(m_Reg.m_AudioIntrReg);
    uint64_t Generation = 0; // the buffer's RDRAM image, only used when saving
    State.Value(Generation);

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
    m_Plugins->RSP()->LoadRollbackState(RspState);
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

bool CN64System::LoadStateFromOtherMachine(const std::vector<uint8_t> & Buffer, uint32_t SaveUsing)
{
    // Which save chip the game uses is found out while it runs (the first
    // DMA to the cartridge's save area decides) and is not in a snapshot:
    // a machine that never ran those ticks would pick again, maybe otherwise
    m_SaveUsing = (SAVE_CHIP_TYPE)SaveUsing;
    if (!LoadStateFromBuffer(Buffer))
    {
        return false;
    }
    // LoadStateFromBuffer only drops compiled code in pages that differ;
    // code this machine compiled for its own earlier ticks may be linked
    // in ways that fit only them
    if (m_Recomp != nullptr)
    {
        m_Recomp->ResetRecompCode(true);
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
