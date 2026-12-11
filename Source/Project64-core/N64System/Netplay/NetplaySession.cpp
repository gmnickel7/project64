#include "stdafx.h"

#include "NetplaySession.h"
#include "NetplayWire.h"
#include <chrono>
#include <random>
#include <stdlib.h>
#include <thread>

namespace
{
std::mutex g_ActiveLock;
std::shared_ptr<CNetplaySession> g_Active;

enum
{
    MaxInputsPerPacket = 120,
    MaxSaveSize = 16 * 1024 * 1024,
};
} // namespace

CNetplaySession::CNetplaySession(Role SessionRole) :
    m_Role(SessionRole),
    m_SentConnected(false),
    m_SentClosed(false),
    m_Started(false),
    m_Seed(0),
    m_InputDelay(2),
    m_SaveBegun(false),
    m_SaveDone(false),
    m_SaveSize(0),
    m_SaveHash(0)
{
}

CNetplaySession::~CNetplaySession()
{
    m_Link.Close("left");
}

void CNetplaySession::SetActive(const std::shared_ptr<CNetplaySession> & Session)
{
    std::lock_guard<std::mutex> Guard(g_ActiveLock);
    g_Active = Session;
}

std::shared_ptr<CNetplaySession> CNetplaySession::Active()
{
    std::lock_guard<std::mutex> Guard(g_ActiveLock);
    return g_Active;
}

bool CNetplaySession::Host(uint16_t Port)
{
    return m_Link.Host(Port);
}

bool CNetplaySession::Join(const NetAddress & HostAddress)
{
    return m_Link.Join(HostAddress);
}

void CNetplaySession::Leave(const std::string & Reason)
{
    m_Link.Close(Reason);
}

// ---------------------------------------------------------------------------
// Wire format
// ---------------------------------------------------------------------------

uint64_t CNetplaySession::HashBytes(const uint8_t * Data, size_t Size, uint64_t Seed)
{
    // Four independent lanes so the multiplies overlap; about 1 ms for 8 MB
    const uint64_t Prime = 0x9E3779B97F4A7C15ULL;
    uint64_t h[4] = {Seed ^ 0x243F6A8885A308D3ULL, Seed ^ 0x13198A2E03707344ULL, Seed ^ 0xA4093822299F31D0ULL, Seed ^ 0x082EFA98EC4E6C89ULL};
    size_t i = 0;
    for (; i + 32 <= Size; i += 32)
    {
        for (int Lane = 0; Lane < 4; Lane++)
        {
            uint64_t w;
            memcpy(&w, Data + i + Lane * 8, 8);
            h[Lane] = (h[Lane] ^ w) * Prime;
            h[Lane] ^= h[Lane] >> 29;
        }
    }
    uint64_t Result = (uint64_t)Size * Prime;
    for (; i < Size; i++)
    {
        Result = (Result ^ Data[i]) * Prime;
    }
    for (int Lane = 0; Lane < 4; Lane++)
    {
        Result = (Result ^ h[Lane]) * Prime;
        Result ^= Result >> 31;
    }
    return Result;
}

void CNetplaySession::EncodeInputPacket(const NetplayInputPacket & Packet, std::vector<uint8_t> & Out)
{
    Out.clear();
    CNetWriter w(Out);
    w.U8(Msg_Input);
    w.U64(Packet.FirstTick);
    size_t Count = Packet.Inputs.size() > (size_t)MaxInputsPerPacket ? (size_t)MaxInputsPerPacket : Packet.Inputs.size();
    w.U8((uint8_t)Count);
    for (size_t i = 0; i < Count; i++)
    {
        w.U32(Packet.Inputs[i]);
    }
    w.U64(Packet.AckTick);
    w.U64(Packet.LiveTick);
    w.U64(Packet.PositionMilli);
    w.U64((uint64_t)Packet.SentUs);
    w.U64(Packet.HashTick);
    w.U64(Packet.Hash);
}

bool CNetplaySession::DecodeInputPacket(const std::vector<uint8_t> & Data, NetplayInputPacket & Packet)
{
    CNetReader r(Data);
    if (r.U8() != Msg_Input)
    {
        return false;
    }
    Packet.FirstTick = r.U64();
    size_t Count = r.U8();
    Packet.Inputs.resize(Count);
    for (size_t i = 0; i < Count; i++)
    {
        Packet.Inputs[i] = r.U32();
    }
    Packet.AckTick = r.U64();
    Packet.LiveTick = r.U64();
    Packet.PositionMilli = r.U64();
    Packet.SentUs = (double)r.U64();
    Packet.HashTick = r.U64();
    Packet.Hash = r.U64();
    return !r.Bad();
}

void CNetplaySession::EncodeInfo(const NetplayPeerInfo & Info, std::vector<uint8_t> & Out)
{
    Out.clear();
    CNetWriter w(Out);
    w.U8(Msg_Info);
    w.Str(Info.Nickname);
    w.Str(Info.EmulatorVersion);
    w.Str(Info.GfxPlugin);
    w.Str(Info.RomName);
    w.U32(Info.RomCrc1);
    w.U32(Info.RomCrc2);
    size_t Count = Info.Settings.size() > 64 ? 64 : Info.Settings.size();
    w.U8((uint8_t)Count);
    for (size_t i = 0; i < Count; i++)
    {
        w.Str(Info.Settings[i].Key);
        w.Str(Info.Settings[i].Label);
        w.Str(Info.Settings[i].Value);
    }
    // After everything older builds read: the values as stored
    for (size_t i = 0; i < Count; i++)
    {
        w.U32(Info.Settings[i].Raw);
    }
}

bool CNetplaySession::DecodeInfo(const std::vector<uint8_t> & Data, NetplayPeerInfo & Info)
{
    CNetReader r(Data);
    if (r.U8() != Msg_Info)
    {
        return false;
    }
    Info.Nickname = r.Str();
    Info.EmulatorVersion = r.Str();
    Info.GfxPlugin = r.Str();
    Info.RomName = r.Str();
    Info.RomCrc1 = r.U32();
    Info.RomCrc2 = r.U32();
    size_t Count = r.U8();
    Info.Settings.clear();
    for (size_t i = 0; i < Count && !r.Bad(); i++)
    {
        NetplaySetting Setting;
        Setting.Key = r.Str();
        Setting.Label = r.Str();
        Setting.Value = r.Str();
        Info.Settings.push_back(Setting);
    }
    if (!r.Bad() && Count != 0 && r.Remaining() >= Count * 4)
    {
        for (size_t i = 0; i < Count; i++)
        {
            Info.Settings[i].Raw = r.U32();
            Info.Settings[i].HasRaw = true;
        }
    }
    return !r.Bad();
}

// ---------------------------------------------------------------------------
// Lobby
// ---------------------------------------------------------------------------

bool CNetplaySession::PollEvent(Event & Out)
{
    CNetplayLink::State State = m_Link.GetState();
    if (State == CNetplayLink::State_Connected && !m_SentConnected)
    {
        m_SentConnected = true;
        Out = Event();
        Out.Kind = Ev_Connected;
        return true;
    }

    std::vector<uint8_t> Message;
    while (m_Link.PopReliable(Message))
    {
        CNetReader r(Message);
        uint8_t Type = r.U8();
        Out = Event();
        switch (Type)
        {
        case Msg_Info:
            if (DecodeInfo(Message, Out.Info))
            {
                m_PeerNickname = Out.Info.Nickname;
                Out.Kind = Ev_PeerInfo;
                return true;
            }
            break;
        case Msg_Ready:
            Out.Kind = Ev_PeerReady;
            Out.Flag = r.U8() != 0;
            return true;
        case Msg_InputDelay:
            if (m_Role == Role_Joiner)
            {
                m_InputDelay = r.U8();
                Out.Kind = Ev_InputDelay;
                Out.Value = m_InputDelay;
                return true;
            }
            break;
        case Msg_Start:
            if (m_Role == Role_Joiner)
            {
                m_Seed = r.U32();
                m_InputDelay = r.U8();
                if (!r.Bad())
                {
                    m_Started = true;
                    Out.Kind = Ev_Start;
                    Out.Value = m_InputDelay;
                    Out.Seed = m_Seed;
                    return true;
                }
            }
            break;
        default:
            HandleGameReliable(Message); // the host's save can follow Start closely
            break;
        }
    }

    if (State == CNetplayLink::State_Closed && !m_SentClosed)
    {
        m_SentClosed = true;
        Out = Event();
        Out.Kind = Ev_Closed;
        Out.Text = m_Link.CloseReason();
        return true;
    }
    return false;
}

void CNetplaySession::SendInfo(const NetplayPeerInfo & Info)
{
    std::vector<uint8_t> Message;
    EncodeInfo(Info, Message);
    m_Link.SendReliable(Message);
}

void CNetplaySession::SendReady(bool Ready)
{
    std::vector<uint8_t> Message;
    CNetWriter w(Message);
    w.U8(Msg_Ready);
    w.U8(Ready ? 1 : 0);
    m_Link.SendReliable(Message);
}

void CNetplaySession::SendInputDelay(uint32_t Ticks)
{
    if (m_Role != Role_Host)
    {
        return;
    }
    m_InputDelay = Ticks;
    std::vector<uint8_t> Message;
    CNetWriter w(Message);
    w.U8(Msg_InputDelay);
    w.U8((uint8_t)Ticks);
    m_Link.SendReliable(Message);
}

void CNetplaySession::SendStart(uint32_t InputDelay)
{
    if (m_Role != Role_Host)
    {
        return;
    }
    std::random_device Random;
    m_Seed = Random() ^ (uint32_t)std::chrono::steady_clock::now().time_since_epoch().count();
    // Test switch: a fixed power-on seed makes a recorded run take the same
    // path every time (PJ64_NETPLAY_SEED=decimal or 0x hex, host only)
    const char * FixedSeed = getenv("PJ64_NETPLAY_SEED");
    if (FixedSeed != nullptr && FixedSeed[0] != '\0')
    {
        m_Seed = (uint32_t)strtoul(FixedSeed, nullptr, 0);
    }
    m_InputDelay = InputDelay;
    m_Started = true;
    std::vector<uint8_t> Message;
    CNetWriter w(Message);
    w.U8(Msg_Start);
    w.U32(m_Seed);
    w.U8((uint8_t)m_InputDelay);
    m_Link.SendReliable(Message);
}

// ---------------------------------------------------------------------------
// Game
// ---------------------------------------------------------------------------

void CNetplaySession::SendSave(const std::vector<uint8_t> & Image)
{
    std::vector<uint8_t> Message;
    {
        CNetWriter w(Message);
        w.U8(Msg_SaveBegin);
        w.U32((uint32_t)Image.size());
        w.U64(HashBytes(Image.data(), Image.size()));
    }
    m_Link.SendReliable(Message);
    for (size_t Offset = 0; Offset < Image.size(); Offset += SaveChunkSize)
    {
        size_t Size = Image.size() - Offset < (size_t)SaveChunkSize ? Image.size() - Offset : (size_t)SaveChunkSize;
        Message.clear();
        CNetWriter w(Message);
        w.U8(Msg_SaveChunk);
        w.U32((uint32_t)Offset);
        w.Bytes(&Image[Offset], Size);
        m_Link.SendReliable(Message);
    }
    Message.clear();
    CNetWriter w(Message);
    w.U8(Msg_SaveEnd);
    m_Link.SendReliable(Message);
}

void CNetplaySession::HandleGameReliable(const std::vector<uint8_t> & Message)
{
    CNetReader r(Message);
    switch (r.U8())
    {
    case Msg_SaveBegin:
        m_SaveSize = r.U32();
        m_SaveHash = r.U64();
        if (!r.Bad() && m_SaveSize <= MaxSaveSize)
        {
            m_SaveBegun = true;
            m_SaveImage.assign(m_SaveSize, 0xFF);
        }
        break;
    case Msg_SaveChunk:
        if (m_SaveBegun)
        {
            uint32_t Offset = r.U32();
            size_t Size = r.Remaining();
            if (!r.Bad() && (size_t)Offset + Size <= m_SaveImage.size())
            {
                r.Bytes(&m_SaveImage[Offset], Size);
            }
        }
        break;
    case Msg_SaveEnd:
        if (m_SaveBegun)
        {
            m_SaveDone = true;
        }
        break;
    default:
        break; // lobby messages that arrived late are ignored
    }
}

bool CNetplaySession::ReceiveSave(std::vector<uint8_t> & Image, int TimeoutMs, std::string & Error)
{
    double Deadline = CNetplayLink::NowUs() + TimeoutMs * 1000.0;
    std::vector<uint8_t> Message;
    while (!m_SaveDone)
    {
        while (!m_SaveDone && m_Link.PopReliable(Message))
        {
            HandleGameReliable(Message);
        }
        if (m_SaveDone)
        {
            break;
        }
        if (m_Link.GetState() == CNetplayLink::State_Closed)
        {
            Error = m_Link.CloseReason();
            return false;
        }
        if (CNetplayLink::NowUs() > Deadline)
        {
            Error = "The host's save did not arrive in time.";
            return false;
        }
        m_Link.WaitForMessage(20);
    }
    if (HashBytes(m_SaveImage.data(), m_SaveImage.size()) != m_SaveHash)
    {
        Error = "The host's save arrived damaged.";
        return false;
    }
    Image = m_SaveImage;
    return true;
}

void CNetplaySession::SendInputPacket(const NetplayInputPacket & Packet)
{
    std::vector<uint8_t> Message;
    EncodeInputPacket(Packet, Message);
    m_Link.SendUnreliable(Message);
}

bool CNetplaySession::ReceiveInputPacket(NetplayInputPacket & Packet)
{
    std::vector<uint8_t> Message;
    while (m_Link.PopReliable(Message))
    {
        HandleGameReliable(Message);
    }
    while (m_Link.PopUnreliable(Message))
    {
        if (DecodeInputPacket(Message, Packet))
        {
            return true;
        }
    }
    return false;
}
