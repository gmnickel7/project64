#include "stdafx.h"

#include "NetplayInputs.h"
#include <algorithm>
#include <string.h>

CNetplayInputs::CNetplayInputs(int LocalPort, uint32_t InputDelay, int Players, uint32_t RunAhead) :
    m_LocalPort(0),
    m_Players(Players < 2 ? 2 : (Players > MaxPlayers ? MaxPlayers : Players)),
    m_Delay(InputDelay),
    m_RunAhead(InputDelay != 0 ? 0 : (RunAhead > (uint32_t)MaxRunAhead ? (uint32_t)MaxRunAhead : RunAhead)),
    m_LocalLatest(0),
    m_RollbackFrom(0),
    m_Mispredictions(0),
    m_Local(RingSize),
    m_UsedLocal(RingSize)
{
    for (size_t i = 0; i < RingSize; i++)
    {
        m_UsedLocal[i].Tick = UINT64_MAX;
        m_UsedLocal[i].Buttons = 0;
    }
    m_LocalPort = LocalPort < 0 ? 0 : (LocalPort >= m_Players ? m_Players - 1 : LocalPort);
    for (size_t i = 0; i < RingSize; i++)
    {
        m_Local[i].Tick = UINT64_MAX;
        m_Local[i].Buttons = 0;
    }
    // The first ticks have no input on any side: the delay means nothing was
    // read for them yet, and the warm-up ticks are blank on purpose
    uint64_t Blank = m_Delay > WarmupTicks ? m_Delay : (uint64_t)WarmupTicks;
    for (int Port = 0; Port < MaxPlayers; Port++)
    {
        m_RemoteConfirmed[Port] = Blank;
        if (!IsRemotePort(Port))
        {
            continue;
        }
        m_Remote[Port].resize(RingSize);
        m_UsedRemote[Port].resize(RingSize);
        m_Hint[Port].resize(RingSize);
        for (size_t i = 0; i < RingSize; i++)
        {
            m_Remote[Port][i].Tick = m_UsedRemote[Port][i].Tick = m_Hint[Port][i].Tick = UINT64_MAX;
            m_Remote[Port][i].Buttons = m_UsedRemote[Port][i].Buttons = m_Hint[Port][i].Buttons = 0;
        }
        for (uint64_t Tick = 1; Tick <= Blank; Tick++)
        {
            SLOT & Remote = m_Remote[Port][Tick % RingSize];
            Remote.Tick = Tick;
            Remote.Buttons = 0;
        }
    }
    for (uint64_t Tick = 1; Tick <= Blank; Tick++)
    {
        SLOT & Local = m_Local[Tick % RingSize];
        Local.Tick = Tick;
        Local.Buttons = 0;
    }
    m_LocalLatest = Blank;
}

uint64_t CNetplayInputs::AddLocalInput(uint64_t Tick, uint32_t Buttons)
{
    if (Tick + m_Delay <= m_RunAhead)
    {
        return 0; // run-ahead: before the first tick
    }
    uint64_t Target = Tick + m_Delay - m_RunAhead;
    if (Target <= m_LocalLatest)
    {
        return Target; // a blank warm-up tick (delay 0 or 1, or run-ahead)
    }
    // Ticks are added in order, so Target == m_LocalLatest + 1
    SLOT & Slot = m_Local[Target % RingSize];
    Slot.Tick = Target;
    Slot.Buttons = Buttons;
    m_LocalLatest = Target;
    if (m_RunAhead != 0)
    {
        // The tick already ran, with a guess
        SLOT & Used = m_UsedLocal[Target % RingSize];
        if (Used.Tick == Target && Used.Buttons != Buttons)
        {
            Used.Buttons = Buttons;
            Mispredicted(Target);
        }
    }
    return Target;
}

void CNetplayInputs::Mispredicted(uint64_t Tick)
{
    m_Mispredictions += 1;
    m_MispredictedTicks.push_back(Tick);
    if (m_RollbackFrom == 0 || Tick < m_RollbackFrom)
    {
        m_RollbackFrom = Tick;
    }
}

void CNetplayInputs::OverrideLocal(uint64_t Tick, uint32_t Buttons, uint64_t LiveTick)
{
    if (Tick == 0 || Tick > m_LocalLatest + 1 || Tick + RingSize / 2 <= m_LocalLatest)
    {
        return;
    }
    SLOT & Slot = m_Local[Tick % RingSize];
    bool Had = Slot.Tick == Tick;
    if (Had && Slot.Buttons == Buttons)
    {
        return;
    }
    Slot.Tick = Tick;
    Slot.Buttons = Buttons;
    if (Tick > m_LocalLatest)
    {
        m_LocalLatest = Tick;
    }
    // Run-ahead: a tick with no input of ours yet may have run with a guess
    SLOT & Used = m_UsedLocal[Tick % RingSize];
    bool Guessed = !Had && m_RunAhead != 0 && Used.Tick == Tick && Used.Buttons != Buttons;
    if (Used.Tick == Tick)
    {
        Used.Buttons = Buttons;
    }
    if ((Had || Guessed) && Tick <= LiveTick)
    {
        Mispredicted(Tick);
    }
}

bool CNetplayInputs::LocalInput(uint64_t Tick, uint32_t & Buttons) const
{
    const SLOT & Slot = m_Local[Tick % RingSize];
    if (Slot.Tick != Tick)
    {
        Buttons = 0;
        return false;
    }
    Buttons = Slot.Buttons;
    return true;
}

uint64_t CNetplayInputs::RemoteConfirmed() const
{
    uint64_t Lowest = UINT64_MAX;
    for (int Port = 0; Port < m_Players; Port++)
    {
        if (Port != m_LocalPort && m_RemoteConfirmed[Port] < Lowest)
        {
            Lowest = m_RemoteConfirmed[Port];
        }
    }
    return Lowest == UINT64_MAX ? m_LocalLatest : Lowest;
}

uint64_t CNetplayInputs::RemoteConfirmed(int Port) const
{
    if (Port == m_LocalPort)
    {
        return m_LocalLatest;
    }
    return IsRemotePort(Port) ? m_RemoteConfirmed[Port] : 0;
}

int CNetplayInputs::SlowestRemotePort() const
{
    int Slowest = -1;
    for (int Port = 0; Port < m_Players; Port++)
    {
        if (Port != m_LocalPort && (Slowest < 0 || m_RemoteConfirmed[Port] < m_RemoteConfirmed[Slowest]))
        {
            Slowest = Port;
        }
    }
    return Slowest;
}

bool CNetplayInputs::FindRemote(int Port, uint64_t Tick, uint32_t & Buttons) const
{
    const SLOT & Slot = m_Remote[Port][Tick % RingSize];
    if (Slot.Tick != Tick)
    {
        return false;
    }
    Buttons = Slot.Buttons;
    return true;
}

bool CNetplayInputs::KnownInput(int Port, uint64_t Tick, uint32_t & Buttons) const
{
    if (Port == m_LocalPort)
    {
        return LocalInput(Tick, Buttons);
    }
    Buttons = 0;
    return IsRemotePort(Port) && FindRemote(Port, Tick, Buttons);
}

bool CNetplayInputs::AddRemoteInput(int Port, uint64_t Tick, uint32_t Buttons)
{
    if (!IsRemotePort(Port))
    {
        return false;
    }
    uint64_t & Confirmed = m_RemoteConfirmed[Port];
    if (Tick == 0 || Tick + RingSize / 2 <= Confirmed || Tick > Confirmed + RingSize / 2)
    {
        return true; // too old to matter, or impossibly far ahead
    }
    uint32_t Known;
    if (FindRemote(Port, Tick, Known))
    {
        return Known == Buttons;
    }
    if (Tick <= Confirmed)
    {
        return true; // fell out of the ring already
    }
    SLOT & Slot = m_Remote[Port][Tick % RingSize];
    Slot.Tick = Tick;
    Slot.Buttons = Buttons;
    while (FindRemote(Port, Confirmed + 1, Known))
    {
        Confirmed += 1;
    }

    CheckUsed(Port, Tick, Buttons);
    return true;
}

void CNetplayInputs::CheckUsed(int Port, uint64_t Tick, uint32_t Buttons)
{
    SLOT & Used = m_UsedRemote[Port][Tick % RingSize];
    if (Used.Tick == Tick && Used.Buttons != Buttons)
    {
        m_Mispredictions += 1;
        m_MispredictedTicks.push_back(Tick);
        if (m_RollbackFrom == 0 || Tick < m_RollbackFrom)
        {
            m_RollbackFrom = Tick;
        }
        // The replay uses the right input; a later copy of the same input
        // must not count as a second misprediction
        Used.Buttons = Buttons;
    }
}

bool CNetplayInputs::FindHint(int Port, uint64_t Tick, uint32_t & Buttons) const
{
    const SLOT & Slot = m_Hint[Port][Tick % RingSize];
    if (Slot.Tick != Tick)
    {
        return false;
    }
    Buttons = Slot.Buttons;
    return true;
}

void CNetplayInputs::AddHint(int Port, uint64_t Tick, uint32_t Buttons)
{
    if (!IsRemotePort(Port))
    {
        return;
    }
    uint64_t Confirmed = m_RemoteConfirmed[Port];
    uint32_t Known;
    if (Tick <= Confirmed || Tick > Confirmed + RingSize / 2 || FindRemote(Port, Tick, Known))
    {
        return;
    }
    SLOT & Slot = m_Hint[Port][Tick % RingSize];
    if (Slot.Tick == Tick && Slot.Buttons == Buttons)
    {
        return;
    }
    Slot.Tick = Tick;
    Slot.Buttons = Buttons;
    CheckUsed(Port, Tick, Buttons);
}

uint64_t CNetplayInputs::HintedThrough(int Port) const
{
    if (!IsRemotePort(Port))
    {
        return RemoteConfirmed(Port);
    }
    uint64_t Tick = m_RemoteConfirmed[Port];
    uint32_t Buttons;
    while (Tick - m_RemoteConfirmed[Port] < RingSize / 2 && (FindRemote(Port, Tick + 1, Buttons) || FindHint(Port, Tick + 1, Buttons)))
    {
        Tick += 1;
    }
    return Tick;
}

uint32_t CNetplayInputs::PredictRemote(int Port, uint64_t Tick) const
{
    uint32_t Buttons = 0;
    if (FindRemote(Port, Tick, Buttons))
    {
        return Buttons;
    }
    if (FindHint(Port, Tick, Buttons))
    {
        return Buttons;
    }
    // Repeat the newest input received (or heard straight from the player)
    // before this tick
    uint64_t Confirmed = m_RemoteConfirmed[Port];
    for (uint64_t Back = Tick - 1; Back > Confirmed && Tick - Back < RingSize / 2; Back--)
    {
        if (FindRemote(Port, Back, Buttons) || FindHint(Port, Back, Buttons))
        {
            return Buttons;
        }
    }
    FindRemote(Port, Confirmed, Buttons);
    return Buttons;
}

void CNetplayInputs::InputsForTick(uint64_t Tick, uint32_t Buttons[4])
{
    for (int Port = 0; Port < MaxPlayers; Port++)
    {
        Buttons[Port] = 0;
        if (Port == m_LocalPort)
        {
            if (!LocalInput(Tick, Buttons[Port]) && m_RunAhead != 0 && Tick > m_LocalLatest)
            {
                // Run-ahead: not read yet; the newest reading, repeated
                LocalInput(m_LocalLatest, Buttons[Port]);
            }
            if (m_RunAhead != 0)
            {
                SLOT & Used = m_UsedLocal[Tick % RingSize];
                Used.Tick = Tick;
                Used.Buttons = Buttons[Port];
            }
        }
        else if (IsRemotePort(Port))
        {
            uint32_t Remote = PredictRemote(Port, Tick);
            SLOT & Used = m_UsedRemote[Port][Tick % RingSize];
            Used.Tick = Tick;
            Used.Buttons = Remote;
            Buttons[Port] = Remote;
        }
    }
}

uint64_t CNetplayInputs::TakeRollbackTick()
{
    uint64_t Tick = m_RollbackFrom;
    m_RollbackFrom = 0;
    m_MispredictedTicks.clear();
    return Tick;
}

void CNetplayInputs::TakeMispredictedTicks(std::vector<uint64_t> & Ticks)
{
    Ticks.swap(m_MispredictedTicks);
    m_MispredictedTicks.clear();
    std::sort(Ticks.begin(), Ticks.end());
    Ticks.erase(std::unique(Ticks.begin(), Ticks.end()), Ticks.end());
    m_RollbackFrom = 0;
}
