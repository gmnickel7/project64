#include "stdafx.h"

#include "NetplayInputs.h"
#include <algorithm>
#include <string.h>

CNetplayInputs::CNetplayInputs(int LocalPort, uint32_t InputDelay) :
    m_LocalPort(LocalPort == 0 ? 0 : 1),
    m_Delay(InputDelay),
    m_LocalLatest(0),
    m_RemoteConfirmed(0),
    m_RollbackFrom(0),
    m_Mispredictions(0),
    m_Local(RingSize),
    m_Remote(RingSize),
    m_UsedRemote(RingSize)
{
    for (size_t i = 0; i < RingSize; i++)
    {
        m_Local[i].Tick = m_Remote[i].Tick = m_UsedRemote[i].Tick = UINT64_MAX;
        m_Local[i].Buttons = m_Remote[i].Buttons = m_UsedRemote[i].Buttons = 0;
    }
    // The first ticks have no input on either side: the delay means nothing was
    // read for them yet, and the warm-up ticks are blank on purpose
    uint64_t Blank = m_Delay > WarmupTicks ? m_Delay : (uint64_t)WarmupTicks;
    for (uint64_t Tick = 1; Tick <= Blank; Tick++)
    {
        SLOT & Local = m_Local[Tick % RingSize];
        Local.Tick = Tick;
        Local.Buttons = 0;
        SLOT & Remote = m_Remote[Tick % RingSize];
        Remote.Tick = Tick;
        Remote.Buttons = 0;
    }
    m_LocalLatest = Blank;
    m_RemoteConfirmed = Blank;
}

uint64_t CNetplayInputs::AddLocalInput(uint64_t Tick, uint32_t Buttons)
{
    uint64_t Target = Tick + m_Delay;
    if (Target <= m_LocalLatest)
    {
        return Target; // a blank warm-up tick (delay 0 or 1)
    }
    // Ticks are added in order, so Target == m_LocalLatest + 1
    SLOT & Slot = m_Local[Target % RingSize];
    Slot.Tick = Target;
    Slot.Buttons = Buttons;
    m_LocalLatest = Target;
    return Target;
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

bool CNetplayInputs::FindRemote(uint64_t Tick, uint32_t & Buttons) const
{
    const SLOT & Slot = m_Remote[Tick % RingSize];
    if (Slot.Tick != Tick)
    {
        return false;
    }
    Buttons = Slot.Buttons;
    return true;
}

bool CNetplayInputs::AddRemoteInput(uint64_t Tick, uint32_t Buttons)
{
    if (Tick == 0 || Tick + RingSize / 2 <= m_RemoteConfirmed || Tick > m_RemoteConfirmed + RingSize / 2)
    {
        return true; // too old to matter, or impossibly far ahead
    }
    uint32_t Known;
    if (FindRemote(Tick, Known))
    {
        return Known == Buttons;
    }
    if (Tick <= m_RemoteConfirmed)
    {
        return true; // fell out of the ring already
    }
    SLOT & Slot = m_Remote[Tick % RingSize];
    Slot.Tick = Tick;
    Slot.Buttons = Buttons;
    while (FindRemote(m_RemoteConfirmed + 1, Known))
    {
        m_RemoteConfirmed += 1;
    }

    const SLOT & Used = m_UsedRemote[Tick % RingSize];
    if (Used.Tick == Tick && Used.Buttons != Buttons)
    {
        m_Mispredictions += 1;
        m_MispredictedTicks.push_back(Tick);
        if (m_RollbackFrom == 0 || Tick < m_RollbackFrom)
        {
            m_RollbackFrom = Tick;
        }
    }
    return true;
}

uint32_t CNetplayInputs::PredictRemote(uint64_t Tick) const
{
    uint32_t Buttons = 0;
    if (FindRemote(Tick, Buttons))
    {
        return Buttons;
    }
    // Repeat the newest input received before this tick
    for (uint64_t Back = Tick - 1; Back > m_RemoteConfirmed && Tick - Back < RingSize / 2; Back--)
    {
        if (FindRemote(Back, Buttons))
        {
            return Buttons;
        }
    }
    FindRemote(m_RemoteConfirmed, Buttons);
    return Buttons;
}

void CNetplayInputs::InputsForTick(uint64_t Tick, uint32_t Buttons[4])
{
    uint32_t Local = 0;
    LocalInput(Tick, Local);
    uint32_t Remote = PredictRemote(Tick);
    SLOT & Used = m_UsedRemote[Tick % RingSize];
    Used.Tick = Tick;
    Used.Buttons = Remote;

    Buttons[0] = m_LocalPort == 0 ? Local : Remote;
    Buttons[1] = m_LocalPort == 0 ? Remote : Local;
    Buttons[2] = 0;
    Buttons[3] = 0;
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
    m_RollbackFrom = 0;
}
