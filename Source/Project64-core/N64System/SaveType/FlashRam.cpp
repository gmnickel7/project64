#include "stdafx.h"

#include <Common\path.h>
#include <Project64-core\N64System\Mips\MemoryVirtualMem.h>
#include <Project64-core\N64System\SaveType\FlashRam.h>
#include <Project64-core\N64System\SystemGlobals.h>

CFlashRam::CFlashRam(bool ReadOnly) :
    m_FlashRamPointer(nullptr),
    m_FlashFlag(FLASHRAM_MODE_NOPES),
    m_FlashStatus(0),
    m_FlashRAM_Offset(0),
    m_ReadOnly(ReadOnly)
{
}

CFlashRam::~CFlashRam()
{
}

void CFlashRam::DmaFromFlashram(uint8_t * dest, int32_t StartOffset, int32_t len)
{
    uint8_t FlipBuffer[0x10000];

    switch (m_FlashFlag)
    {
    case FLASHRAM_MODE_READ:
        if (m_RollbackMode)
        {
            if (!LoadMemoryImage() || (len & 3) != 0)
            {
                return;
            }
            StartOffset = StartOffset << 1;
            for (int32_t count = 0; count < len; count++)
            {
                uint32_t Offset = (uint32_t)(StartOffset + count);
                dest[count] = Offset < m_Memory.size() ? m_Memory[Offset] : 0xFF;
            }
            break;
        }
        if (!m_File.IsOpen() && !LoadFlashram())
        {
            return;
        }
        if (len > sizeof(FlipBuffer))
        {
            if (g_DebugSettings.haveDebugger)
            {
                g_Notify->DisplayError(stdstr_f("%s: DmaFromFlashram FlipBuffer to small (len: %d)", __FUNCTION__, len).c_str());
            }
            len = sizeof(FlipBuffer);
        }
        if ((len & 3) != 0)
        {
            if (g_DebugSettings.haveDebugger)
            {
                g_Notify->DisplayError(stdstr_f("%s: Unaligned flash RAM read?", __FUNCTION__).c_str());
            }
            return;
        }
        memset(FlipBuffer, 0, sizeof(FlipBuffer));
        StartOffset = StartOffset << 1;
        m_File.Seek(StartOffset, CFile::begin);
        m_File.Read(FlipBuffer, len);

        for (int32_t count = m_File.GetLength(); count < len; count++)
        {
            FlipBuffer[count] = 0xFF;
        }

        for (int32_t count = 0; count < len; count += 4)
        {
            *(uint32_t *)(dest + count) = *(uint32_t *)&FlipBuffer[count];
        }
        break;
    case FLASHRAM_MODE_STATUS:
        if (StartOffset != 0 && len != 8)
        {
            if (g_DebugSettings.haveDebugger)
            {
                g_Notify->DisplayError(stdstr_f("%s: Reading m_FlashStatus not being handled correctly\nStart: %X len: %X", __FUNCTION__, StartOffset, len).c_str());
            }
        }
        *((uint32_t *)(dest) + 0) = (uint32_t)((m_FlashStatus >> 32) & 0xFFFFFFFF);
        *((uint32_t *)(dest) + 1) = (uint32_t)(m_FlashStatus & 0xFFFFFFFF);
        break;
    default:
        if (g_DebugSettings.haveDebugger)
        {
            g_Notify->DisplayError(stdstr_f("%s: Start: %X, Offset: %X len: %X", __FUNCTION__, dest - g_MMU->Rdram(), StartOffset, len).c_str());
        }
    }
}

void CFlashRam::DmaToFlashram(uint8_t * Source, int32_t StartOffset, int32_t len)
{
    switch (m_FlashFlag)
    {
    case FLASHRAM_MODE_WRITE:
        m_FlashRamPointer = Source;
        break;
    default:
        if (g_DebugSettings.haveDebugger)
        {
            g_Notify->DisplayError(stdstr_f("%s: Start: %X, Offset: %X len: %X", __FUNCTION__, Source - g_MMU->Rdram(), StartOffset, len).c_str());
        }
    }
}

uint32_t CFlashRam::ReadFromFlashStatus(uint32_t PAddr)
{
    switch (PAddr)
    {
    case 0x08000000: return (uint32_t)(m_FlashStatus >> 32);
    default:
        if (g_DebugSettings.haveDebugger)
        {
            g_Notify->DisplayError(stdstr_f("%s: PAddr (%X)", __FUNCTION__, PAddr).c_str());
        }
        break;
    }
    return (uint32_t)(m_FlashStatus >> 32);
}

CPath CFlashRam::SaveFilePath()
{
    CPath FileName(g_Settings->LoadStringVal(Directory_NativeSave).c_str(), stdstr_f("%s.fla", g_Settings->LoadStringVal(Game_GameName).c_str()).c_str());
    if (g_Settings->LoadBool(Setting_UniqueSaveDir))
    {
        FileName.AppendDirectory(g_Settings->LoadStringVal(Game_UniqueSaveDir).c_str());
    }
#ifdef _WIN32
    FileName.NormalizePath(CPath(CPath::MODULE_DIRECTORY));
#endif
    return FileName;
}

bool CFlashRam::ReadSaveFile(std::vector<uint8_t> & Data)
{
    Data.clear();
    CPath FileName = SaveFilePath();
    if (!FileName.Exists())
    {
        return false;
    }
    CFile File;
    if (!File.Open(FileName, CFileBase::modeRead))
    {
        return false;
    }
    uint32_t Length = File.GetLength();
    if (Length > FlashRamSize)
    {
        Length = FlashRamSize;
    }
    Data.resize(Length);
    File.SeekToBegin();
    if (Length > 0 && File.Read(Data.data(), Length) != Length)
    {
        Data.clear();
        return false;
    }
    return true;
}

void CFlashRam::SetNetplayImagePending(WaitForImageFn Wait, void * Context)
{
    m_WaitForImage = Wait;
    m_WaitContext = Context;
}

void CFlashRam::SetNetplayImage(const std::vector<uint8_t> * Image)
{
    m_WaitForImage = nullptr;
    m_WaitContext = nullptr;
    m_HasNetplayImage = Image != nullptr;
    m_NetplayImage.clear();
    if (Image != nullptr)
    {
        m_NetplayImage = *Image;
    }
}

bool CFlashRam::LoadFlashram()
{
    CPath FileName = SaveFilePath();

    if (!FileName.DirectoryExists())
    {
        FileName.DirectoryCreate();
    }

    if (!m_File.Open(FileName, (m_ReadOnly ? CFileBase::modeRead : CFileBase::modeReadWrite) | CFileBase::modeNoTruncate | CFileBase::modeCreate))
    {
        WriteTrace(TraceN64System, TraceError, "Failed to open (%s), ReadOnly = %d", (const char *)FileName, m_ReadOnly);
        g_Notify->DisplayError(GS(MSG_FAIL_OPEN_FLASH));
        return false;
    }
    m_File.SeekToBegin();
    return true;
}

void CFlashRam::WriteToFlashCommand(uint32_t FlashRAM_Command)
{
    uint8_t EmptyBlock[16 * sizeof(int64_t)];

    switch (FlashRAM_Command & 0xFF000000)
    {
    case 0xD2000000:
        switch (m_FlashFlag)
        {
        case FLASHRAM_MODE_NOPES: break;
        case FLASHRAM_MODE_READ: break;
        case FLASHRAM_MODE_STATUS: break;
        case FLASHRAM_MODE_ERASE:
            memset(EmptyBlock, 0xFF, sizeof(EmptyBlock));
            WriteBlock(EmptyBlock, sizeof(EmptyBlock));
            break;
        case FLASHRAM_MODE_WRITE:
            if (m_FlashRamPointer != nullptr)
            {
                uint8_t FlipBuffer[sizeof(EmptyBlock)];
                memcpy(&FlipBuffer[0], m_FlashRamPointer, sizeof(EmptyBlock));
                WriteBlock(FlipBuffer, sizeof(FlipBuffer));
            }
            break;
        default:
            g_Notify->DisplayError(stdstr_f("Writing %X to flash RAM command register\nm_FlashFlag: %d", FlashRAM_Command, m_FlashFlag).c_str());
        }
        m_FlashFlag = FLASHRAM_MODE_NOPES;
        break;
    case 0xE1000000:
        m_FlashFlag = FLASHRAM_MODE_STATUS;
        m_FlashStatus = 0x1111800100C2001E;
        break;
    case 0xF0000000:
    case 0x00000000:
        m_FlashFlag = FLASHRAM_MODE_READ;
        m_FlashStatus = 0x11118004F0000000;
        break;
    case 0x4B000000:
        m_FlashRAM_Offset = (FlashRAM_Command & 0xFFFF) * sizeof(EmptyBlock);
        break;
    case 0x78000000:
        m_FlashFlag = FLASHRAM_MODE_ERASE;
        m_FlashStatus = 0x1111800800C2001E;
        break;
    case 0xB4000000:
        m_FlashFlag = FLASHRAM_MODE_WRITE;
        break;
    case 0xA5000000:
        m_FlashRAM_Offset = (FlashRAM_Command & 0xFFFF) * sizeof(EmptyBlock);
        m_FlashStatus = 0x1111800400C2001E;
        break;
    default:
        if (g_DebugSettings.haveDebugger)
        {
            g_Notify->DisplayError(stdstr_f("Writing %X to flash RAM command register", FlashRAM_Command).c_str());
        }
    }
}
uint32_t CFlashRam::WritesSinceReset = 0;
bool CFlashRam::m_RollbackMode = false;
bool CFlashRam::m_HasNetplayImage = false;
CFlashRam::WaitForImageFn CFlashRam::m_WaitForImage = nullptr;
void * CFlashRam::m_WaitContext = nullptr;
std::vector<uint8_t> CFlashRam::m_NetplayImage;

void CFlashRam::WriteBlock(const uint8_t * Data, uint32_t Size)
{
    if (m_RollbackMode)
    {
        // Held in memory only: the .fla on disk is never changed while rollback is in use
        if (LoadMemoryImage() && m_FlashRAM_Offset + Size <= m_Memory.size())
        {
            memcpy(&m_Memory[m_FlashRAM_Offset], Data, Size);
            WritesSinceReset += 1;
        }
        return;
    }
    if (!m_File.IsOpen() && !LoadFlashram())
    {
        return;
    }
    if (!m_ReadOnly)
    {
        m_File.Seek(m_FlashRAM_Offset, CFile::begin);
        m_File.Write(Data, Size);
        WritesSinceReset += 1;
    }
}

bool CFlashRam::LoadMemoryImage()
{
    if (!m_Memory.empty())
    {
        return true;
    }
    m_Memory.assign(FlashRamSize, 0xFF);
    if (m_WaitForImage != nullptr)
    {
        m_WaitForImage(m_WaitContext); // netplay joiner: the host's save is on its way
    }
    if (m_HasNetplayImage)
    {
        // Netplay: the host's frozen save; the .fla file is never opened
        size_t Length = m_NetplayImage.size() < m_Memory.size() ? m_NetplayImage.size() : m_Memory.size();
        if (Length > 0)
        {
            memcpy(m_Memory.data(), m_NetplayImage.data(), Length);
        }
        return true;
    }
    if (!m_File.IsOpen() && !LoadFlashram())
    {
        return true; // no save yet: behaves like an erased chip
    }
    uint32_t Length = m_File.GetLength();
    if (Length > FlashRamSize)
    {
        Length = FlashRamSize;
    }
    m_File.SeekToBegin();
    if (Length > 0)
    {
        m_File.Read(m_Memory.data(), Length);
    }
    return true;
}

void CFlashRam::SaveRollbackState(CStateWriter & State)
{
    State.Value(m_FlashFlag);
    State.Value(m_FlashStatus);
    State.Value(m_FlashRAM_Offset);
    uint32_t PointerOffset = m_FlashRamPointer != nullptr && g_MMU != nullptr ? (uint32_t)(m_FlashRamPointer - g_MMU->Rdram()) : UINT32_MAX;
    State.Value(PointerOffset);
    if (m_RollbackMode)
    {
        LoadMemoryImage();
        State.Write(m_Memory.data(), m_Memory.size());
    }
}

void CFlashRam::LoadRollbackState(CStateReader & State)
{
    State.Value(m_FlashFlag);
    State.Value(m_FlashStatus);
    State.Value(m_FlashRAM_Offset);
    uint32_t PointerOffset = UINT32_MAX;
    State.Value(PointerOffset);
    m_FlashRamPointer = PointerOffset != UINT32_MAX && g_MMU != nullptr ? g_MMU->Rdram() + PointerOffset : nullptr;
    if (m_RollbackMode)
    {
        LoadMemoryImage();
        State.Read(m_Memory.data(), m_Memory.size());
    }
}
