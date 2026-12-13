// Project64 - A Nintendo 64 emulator
// https://www.pj64-emu.com/
// Copyright(C) 2001-2021 Project64
// Copyright(C) 2000-2015 Azimer
// GNU/GPLv2 licensed: https://gnu.org/licenses/gpl-2.0.html

#include "SoundBase.h"
#include <Common/Util.h>
#include <Project64-audio/AudioMain.h>
#include <Project64-audio/AudioSettings.h>
#include <Project64-audio/trace.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

SoundDriverBase::SoundDriverBase() :
    m_MaxBufferSize(MAX_SIZE),
    m_AI_DMAPrimaryBuffer(nullptr),
    m_AI_DMASecondaryBuffer(nullptr),
    m_AI_DMAPrimaryBytes(0),
    m_AI_DMASecondaryBytes(0),
    m_CurrentReadLoc(0),
    m_CurrentWriteLoc(0),
    m_BufferRemaining(0),
    m_Frequency(0),
    m_SegmentBytes(0),
    m_NetFraction(0),
    m_NetHaveLast(false),
    m_NetLowBytes(0),
    m_NetMode(false),
    m_NetDroppedBytes(0),
    m_NetUnderruns(0),
    m_NetPushes(0),
    m_NetAdjustedBytes(0)
{
    m_NetLast[0] = m_NetLast[1] = 0;
    memset(&m_Buffer, 0, sizeof(m_Buffer));
}

bool SoundDriverBase::Initialize()
{
    return true;
}

void SoundDriverBase::AI_SetFrequency(uint32_t Frequency, uint32_t BufferSize)
{
    if (Frequency != 0 && Frequency == m_Frequency && BufferSize * 2 == m_SegmentBytes)
    {
        // Some games write the rate they already have at every scene change
        // (seen in Minigame Master 64). Remaking the sound buffer for that
        // throws away the queued sound and leaves a short gap: keep playing.
        return;
    }
    SetFrequency(Frequency, BufferSize);
    m_MaxBufferSize = (BufferSize * 8);
    if (m_MaxBufferSize > MAX_SIZE)
    {
        m_MaxBufferSize = MAX_SIZE;
    }
    m_CurrentReadLoc = m_CurrentWriteLoc = m_BufferRemaining = 0;
    m_Frequency = Frequency;
    m_SegmentBytes = BufferSize * 2;
    m_NetFraction = 0;
    m_NetHaveLast = false;
    m_NetMode = false;
}

void SoundDriverBase::SetNetplayMode(bool Netplay)
{
    // Called with m_CS held. Netplay keeps more room in the ring (a game
    // may hand over 50 ms of sound at a time and nothing may ever wait for
    // room), so switching empties it.
    if (m_NetMode == Netplay)
    {
        return;
    }
    m_NetMode = Netplay;
    m_AI_DMAPrimaryBytes = m_AI_DMASecondaryBytes = 0;
    m_AI_DMAPrimaryBuffer = m_AI_DMASecondaryBuffer = nullptr;
    m_CurrentReadLoc = m_CurrentWriteLoc = m_BufferRemaining = 0;
    m_MaxBufferSize = m_SegmentBytes * (Netplay ? 16 : 4);
    if (m_MaxBufferSize > MAX_SIZE || m_MaxBufferSize == 0)
    {
        m_MaxBufferSize = MAX_SIZE;
    }
    m_NetFraction = 0;
    m_NetHaveLast = false;
    m_NetLowBytes = 0;
}

void SoundDriverBase::NetplayPush(const uint8_t * start, uint32_t length)
{
    CGuard guard(m_CS);
    if (m_Frequency == 0 || m_SegmentBytes == 0)
    {
        return;
    }
    SetNetplayMode(true);
    m_NetPushes += 1;

    // Aim: one and a half of the sound card's bites still waiting when new
    // sound arrives (the lowest point), so it doesn't run dry between two
    // arrivals and nothing waits longer than it must
    const uint32_t Target = (m_SegmentBytes + m_SegmentBytes / 2) & ~3u;
    const uint32_t Limit = m_MaxBufferSize - 4;
    if (m_BufferRemaining == 0)
    {
        // First sound, or the sound card ran dry (the game stopped for a
        // moment): one clean gap, then start again at the target
        if (m_NetPushes > 1)
        {
            m_NetUnderruns += 1;
        }
        m_NetLowBytes = (double)Target;
        while (m_BufferRemaining < Target)
        {
            *(uint32_t *)(m_Buffer + m_CurrentWriteLoc) = 0;
            m_CurrentWriteLoc = (m_CurrentWriteLoc + 4) % m_MaxBufferSize;
            m_BufferRemaining += 4;
        }
    }
    else if (m_BufferRemaining > Target + m_SegmentBytes * 4)
    {
        // Far too much waiting (the game ran fast to catch up, or the sound
        // card stalled): throw the oldest away
        uint32_t Drop = (m_BufferRemaining - Target) & ~3u;
        m_CurrentReadLoc = (m_CurrentReadLoc + Drop) % m_MaxBufferSize;
        m_BufferRemaining -= Drop;
        m_NetDroppedBytes += Drop;
        m_NetLowBytes = (double)Target;
    }
    m_NetLowBytes += ((double)m_BufferRemaining - m_NetLowBytes) * 0.05;

    // The sound always plays at the game's own rate, so its pitch never
    // changes. When too much or too little is waiting, a few milliseconds
    // are cut out of or repeated in this piece instead, blended over 2 ms
    // so there is no click.
    const int16_t * In = (const int16_t *)start;
    const uint32_t Frames = (length & ~3u) / 4;
    const uint32_t Blend = m_Frequency / 500;            // 2 ms
    const uint32_t MaxChange = (m_Frequency * 3) / 1000; // 3 ms per piece at most
    const double Slack = (double)(m_SegmentBytes / 4);
    const double Error = m_NetLowBytes - (double)Target;
    uint32_t Change = 0;
    if ((Error > Slack || Error < -Slack) && Frames >= MaxChange + Blend * 2)
    {
        uint32_t Wanted = (uint32_t)((Error > 0 ? Error : -Error) / 4.0);
        Change = Wanted < MaxChange ? Wanted : MaxChange;
    }
    // Output = In[0, P), then In[P + k] fading out into In[Q + k] for
    // k < Blend, then In[Q + Blend, Frames). Q > P repeats nothing and cuts
    // Q - P frames; Q < P repeats P - Q frames.
    uint32_t P = Frames, Q = Frames;
    if (Change != 0 && Error > 0)
    {
        P = Frames - Change - Blend;
        Q = Frames - Blend;
        m_NetLowBytes -= (double)(Change * 4);
        m_NetAdjustedBytes += Change * 4;
    }
    else if (Change != 0)
    {
        P = Frames - Blend;
        Q = Frames - Change - Blend;
        m_NetLowBytes += (double)(Change * 4);
        m_NetAdjustedBytes += Change * 4;
    }
    // N64 sound in memory has the two channels of a frame swapped compared
    // with what the sound card takes.
    const uint32_t Total = P + (Change != 0 ? Blend + (Frames - Q - Blend) : 0);
    for (uint32_t i = 0; i < Total; i++)
    {
        int32_t Left, Right;
        if (i < P)
        {
            Left = In[i * 2 + 1];
            Right = In[i * 2];
        }
        else if (i < P + Blend)
        {
            uint32_t k = i - P;
            uint32_t From = P + k, To = Q + k;
            Left = (In[From * 2 + 1] * (int32_t)(Blend - k) + In[To * 2 + 1] * (int32_t)k) / (int32_t)Blend;
            Right = (In[From * 2] * (int32_t)(Blend - k) + In[To * 2] * (int32_t)k) / (int32_t)Blend;
        }
        else
        {
            uint32_t j = Q + (i - P);
            Left = In[j * 2 + 1];
            Right = In[j * 2];
        }
        if (m_BufferRemaining + 4 > Limit)
        {
            m_NetDroppedBytes += 4;
            continue;
        }
        int16_t * Out = (int16_t *)(m_Buffer + m_CurrentWriteLoc);
        Out[0] = (int16_t)Left;
        Out[1] = (int16_t)Right;
        m_CurrentWriteLoc = (m_CurrentWriteLoc + 4) % m_MaxBufferSize;
        m_BufferRemaining += 4;
    }

    // PJ64_NETPLAY_AUDIO_LOG=file: a line every 10 s or so, for tests
    static const char * LogPath = getenv("PJ64_NETPLAY_AUDIO_LOG");
    if (LogPath != nullptr && LogPath[0] != '\0' && (m_NetPushes % 300) == 0)
    {
        FILE * Log = fopen(LogPath, "a");
        if (Log != nullptr)
        {
            double MsPerByte = 1000.0 / ((double)m_Frequency * 4.0);
            fprintf(Log, "pushes %u, gaps %u, thrown away %.0f ms, waiting at the low point %.1f ms (aim %.1f), now %.1f ms, cut or repeated %.0f ms, chunk %.1f ms\n", m_NetPushes, m_NetUnderruns,
                    (double)m_NetDroppedBytes * MsPerByte, m_NetLowBytes * MsPerByte, (double)Target * MsPerByte, (double)m_BufferRemaining * MsPerByte, (double)m_NetAdjustedBytes * MsPerByte, (double)(length & ~3u) * MsPerByte);
            fclose(Log);
        }
    }
}

void SoundDriverBase::AI_LenChanged(uint8_t * start, uint32_t length)
{
    WriteTrace(TraceAudioDriver, TraceDebug, "Start");
    if (g_settings->NetplayActive())
    {
        NetplayPush(start, length);
        WriteTrace(TraceAudioDriver, TraceDebug, "Done (netplay)");
        return;
    }
    if (m_NetMode)
    {
        CGuard guard(m_CS);
        SetNetplayMode(false);
    }

    // Bleed off some of this buffer to smooth out audio
    if (g_settings->SyncAudio() || !g_settings->FullSpeed())
    {
        while ((m_BufferRemaining) == m_MaxBufferSize)
        {
            pjutil::Sleep(1);
        }
    }

    CGuard guard(m_CS);
    BufferAudio();

    if (m_AI_DMASecondaryBuffer != nullptr)
    {
        WriteTrace(TraceAudioDriver, TraceDebug, "Discarding previous secondary buffer");
    }
    m_AI_DMASecondaryBuffer = start;
    m_AI_DMASecondaryBytes = length;
    if (m_AI_DMAPrimaryBytes == 0)
    {
        m_AI_DMAPrimaryBuffer = m_AI_DMASecondaryBuffer;
        m_AI_DMASecondaryBuffer = nullptr;
        m_AI_DMAPrimaryBytes = m_AI_DMASecondaryBytes;
        m_AI_DMASecondaryBytes = 0;
    }

    *g_AudioInfo.AI_STATUS_REG = AI_STATUS_DMA_BUSY;
    if (m_AI_DMAPrimaryBytes > 0 && m_AI_DMASecondaryBytes > 0)
    {
        *g_AudioInfo.AI_STATUS_REG = (uint32_t)(AI_STATUS_DMA_BUSY | AI_STATUS_FIFO_FULL);
    }
    BufferAudio();
    WriteTrace(TraceAudioDriver, TraceDebug, "Done");
}

void SoundDriverBase::AI_Startup()
{
    WriteTrace(TraceAudioDriver, TraceDebug, "Start");
    m_AI_DMAPrimaryBytes = m_AI_DMASecondaryBytes = 0;
    m_AI_DMAPrimaryBuffer = m_AI_DMASecondaryBuffer = nullptr;
    m_MaxBufferSize = MAX_SIZE;
    m_CurrentReadLoc = m_CurrentWriteLoc = m_BufferRemaining = 0;
    if (Initialize())
    {
        StartAudio();
    }
    WriteTrace(TraceAudioDriver, TraceDebug, "Start");
}

void SoundDriverBase::AI_Shutdown()
{
    StopAudio();
}

void SoundDriverBase::AI_Update(bool Wait)
{
    m_AiUpdateEvent.IsTriggered(Wait ? SyncEvent::INFINITE_TIMEOUT : 0);
}

uint32_t SoundDriverBase::AI_ReadLength()
{
    CGuard guard(m_CS);
    return m_AI_DMAPrimaryBytes & ~0x7;
}

void SoundDriverBase::LoadAiBuffer(uint8_t * start, uint32_t length)
{
    static uint8_t nullBuff[MAX_SIZE];
    uint8_t * ptrStart = start != nullptr ? start : nullBuff;
    uint32_t writePtr = 0, bytesToMove = length;

    if (bytesToMove > m_MaxBufferSize)
    {
        memset(ptrStart, 0, 100);
        return;
    }
    bool DMAEnabled = (*g_AudioInfo.AI_CONTROL_REG & AI_CONTROL_DMA_ON) == AI_CONTROL_DMA_ON;
    if (!DMAEnabled)
    {
        WriteTrace(TraceAudioDriver, TraceVerbose, "Return silence - DMA is disabled");
        memset(ptrStart, 0, bytesToMove);
        return;
    }

    CGuard guard(m_CS);
    WriteTrace(TraceAudioDriver, TraceVerbose, "Step 0: Replace depleted stored buffer for next run");
    BufferAudio();

    WriteTrace(TraceAudioDriver, TraceVerbose, "Step 1: Deplete stored buffer (bytesToMove: 0x%08X m_BufferRemaining: 0x%08X)", bytesToMove, m_BufferRemaining);
    while (bytesToMove > 0 && m_BufferRemaining > 0)
    {
        *(uint32_t *)(ptrStart + writePtr) = *(uint32_t *)(m_Buffer + m_CurrentReadLoc);
        m_CurrentReadLoc += 4;
        writePtr += 4;
        m_CurrentReadLoc %= m_MaxBufferSize;
        m_BufferRemaining -= 4;
        bytesToMove -= 4;
    }

    WriteTrace(TraceAudioDriver, TraceVerbose, "Step 2: Fill bytesToMove (0x%08X) with silence", bytesToMove);
    while (bytesToMove > 0)
    {
        *(uint8_t *)(ptrStart + writePtr) = 0;
        writePtr += 1;
        bytesToMove -= 1;
    }

    WriteTrace(TraceAudioDriver, TraceVerbose, "Step 3: Replace depleted stored buffer for next run");
    BufferAudio();
}

void SoundDriverBase::BufferAudio()
{
    WriteTrace(TraceAudioDriver, TraceVerbose, "Start (m_BufferRemaining: 0x%08X m_MaxBufferSize: 0x%08X m_AI_DMAPrimaryBytes: 0x%08X m_AI_DMASecondaryBytes: 0x%08X)", m_BufferRemaining, m_MaxBufferSize, m_AI_DMAPrimaryBytes, m_AI_DMASecondaryBytes);
    while ((m_BufferRemaining < m_MaxBufferSize) && (m_AI_DMAPrimaryBytes > 0 || m_AI_DMASecondaryBytes > 0))
    {
        *(uint16_t *)(m_Buffer + m_CurrentWriteLoc) = *(uint16_t *)(m_AI_DMAPrimaryBuffer + 2);
        *(uint16_t *)(m_Buffer + m_CurrentWriteLoc + 2) = *(uint16_t *)m_AI_DMAPrimaryBuffer;
        m_CurrentWriteLoc += 4;
        m_AI_DMAPrimaryBuffer += 4;
        m_CurrentWriteLoc %= m_MaxBufferSize;
        m_BufferRemaining += 4;
        m_AI_DMAPrimaryBytes -= 4;
        if (m_AI_DMAPrimaryBytes == 0)
        {
            WriteTrace(TraceAudioDriver, TraceVerbose, "Emptied primary buffer");
            m_AI_DMAPrimaryBytes = m_AI_DMASecondaryBytes;
            m_AI_DMAPrimaryBuffer = m_AI_DMASecondaryBuffer; // Switch
            m_AI_DMASecondaryBytes = 0;
            m_AI_DMASecondaryBuffer = nullptr;
            *g_AudioInfo.AI_STATUS_REG = AI_STATUS_DMA_BUSY;
            *g_AudioInfo.AI_STATUS_REG &= ~AI_STATUS_FIFO_FULL;
            *g_AudioInfo.MI_INTR_REG |= MI_INTR_AI;
            g_AudioInfo.CheckInterrupts();
            if (m_AI_DMAPrimaryBytes == 0)
            {
                *g_AudioInfo.AI_STATUS_REG = 0;
            }
        }
    }
    WriteTrace(TraceAudioDriver, TraceVerbose, "Done (m_BufferRemaining: 0x%08X)", m_BufferRemaining);
}

void SoundDriverBase::SetFrequency(uint32_t /*Frequency*/, uint32_t /*Divider*/)
{
}

void SoundDriverBase::StartAudio()
{
}

void SoundDriverBase::StopAudio()
{
}
