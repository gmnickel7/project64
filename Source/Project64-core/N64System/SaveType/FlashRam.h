#pragma once
#include <Common/path.h>
#include <Project64-core/N64System/Rollback/StateStream.h>
#include <Project64-core/Settings/DebugSettings.h>
#include <vector>

class CFlashRam
{
    enum Modes
    {
        FLASHRAM_MODE_NOPES = 0,
        FLASHRAM_MODE_ERASE = 1,
        FLASHRAM_MODE_WRITE = 2,
        FLASHRAM_MODE_READ = 3,
        FLASHRAM_MODE_STATUS = 4,
    };

public:
    CFlashRam(bool ReadOnly);
    ~CFlashRam();

    void DmaFromFlashram(uint8_t * dest, int32_t StartOffset, int32_t len);
    void DmaToFlashram(uint8_t * Source, int32_t StartOffset, int32_t len);
    uint32_t ReadFromFlashStatus(uint32_t PAddr);
    void WriteToFlashCommand(uint32_t Value);

    // Rollback: while rollback is in use the whole flash chip lives in memory (read from the
    // .fla file once, never written back), so its contents are part of every snapshot and a
    // write inside a rollback window is undone like any other state.
    void SaveRollbackState(CStateWriter & State);
    void LoadRollbackState(CStateReader & State);
    static void SetRollbackMode(bool Enabled)
    {
        m_RollbackMode = Enabled;
    }
    // Netplay: both players run from the host's save, frozen when the game
    // starts. With an image set, rollback mode reads the chip from it instead
    // of the .fla file (an empty image is an erased chip). nullptr clears it.
    static void SetNetplayImage(const std::vector<uint8_t> * Image);
    // Joiner: the host's save is still on its way. The first read of the chip
    // calls Wait, which must call SetNetplayImage before it returns.
    typedef void (*WaitForImageFn)(void * Context);
    static void SetNetplayImagePending(WaitForImageFn Wait, void * Context);
    // Reads this game's .fla file without creating or changing it. False and
    // an empty Data when there is no save yet.
    static bool ReadSaveFile(std::vector<uint8_t> & Data);
    static uint32_t WritesSinceReset;
    enum
    {
        FlashRamSize = 0x20000, // 1 Mbit
    };

private:
    CFlashRam(void);
    CFlashRam(const CFlashRam &);
    CFlashRam & operator=(const CFlashRam &);

    bool LoadFlashram();
    bool LoadMemoryImage();
    void WriteBlock(const uint8_t * Data, uint32_t Size);

    static CPath SaveFilePath();

    static bool m_RollbackMode;
    static bool m_HasNetplayImage;
    static WaitForImageFn m_WaitForImage;
    static void * m_WaitContext;
    static std::vector<uint8_t> m_NetplayImage;
    std::vector<uint8_t> m_Memory; // whole chip, only used in rollback mode
    uint8_t * m_FlashRamPointer;
    Modes m_FlashFlag;
    uint64_t m_FlashStatus;
    uint32_t m_FlashRAM_Offset;
    bool m_ReadOnly;
    CFile m_File;
};
