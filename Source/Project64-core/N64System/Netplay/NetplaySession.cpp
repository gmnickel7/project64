#include "stdafx.h"

#include "NetplaySession.h"
#include "NetplayWire.h"
#include <algorithm>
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
    MaxInputsPerPacket = 120,    // one port
    MaxInputsPerPacketAll = 240, // all ports of one packet together
    MaxSaveSize = 16 * 1024 * 1024,
    MaxStateSize = 64 * 1024 * 1024,
};
} // namespace

CNetplaySession::CNetplaySession(Role SessionRole) :
    m_Role(SessionRole),
    m_Slots(MaxJoiners + 1),
    m_MaxJoiners(MaxJoiners),
    m_SlotsOpen(false),
    m_SentConnected(false),
    m_SentClosed(false),
    m_Started(false),
    m_Seed(0),
    m_InputDelay(2),
    m_LocalReady(false),
    m_HaveLocalInfo(false),
    m_Players(2),
    m_LocalPort(SessionRole == Role_Host ? 0 : 1),
    m_NextPeer(0),
    m_SaveBegun(false),
    m_SaveDone(false),
    m_SaveSize(0),
    m_SaveHash(0)
{
    if (m_Role == Role_Joiner)
    {
        GAME_PEER Peer = {&m_Link, 0, false};
        m_GamePeers.push_back(Peer);
    }
}

CNetplaySession::~CNetplaySession()
{
    for (size_t i = 0; i < m_Slots.size(); i++)
    {
        if (m_Slots[i].Link)
        {
            m_Slots[i].Link->Close("left");
        }
    }
    m_Link.Close("left");
    m_GamePeers.clear();
    for (size_t i = 0; i < m_Slots.size(); i++)
    {
        m_Slots[i].Link.reset();
    }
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

void CNetplaySession::SetMaxJoiners(int Joiners)
{
    m_MaxJoiners = Joiners < 1 ? 1 : (Joiners > MaxJoiners ? (int)MaxJoiners : Joiners);
}

bool CNetplaySession::Host(uint16_t Port)
{
    if (!m_Link.Host(Port))
    {
        return false;
    }
    OpenSlots();
    return true;
}

bool CNetplaySession::HostWithCode(uint16_t Port, const NetAddress & Server, const std::string & PreferredCode)
{
    if (!m_Link.HostWithCode(Port, Server, PreferredCode))
    {
        return false;
    }
    OpenSlots();
    return true;
}

bool CNetplaySession::Join(const NetAddress & HostAddress)
{
    return m_Link.Join(HostAddress);
}

void CNetplaySession::Leave(const std::string & Reason)
{
    for (size_t i = 0; i < m_Slots.size(); i++)
    {
        if (m_Slots[i].Link)
        {
            m_Slots[i].Link->Close(Reason);
        }
    }
    m_Link.Close(Reason);
}

void CNetplaySession::OpenSlots()
{
    // Host: one child link per free slot, waiting on the hub's port
    if (m_Role != Role_Host || m_Started || m_Link.GetState() != CNetplayLink::State_Listening)
    {
        return;
    }
    m_SlotsOpen = true;
    for (int Slot = 1; Slot <= m_MaxJoiners; Slot++)
    {
        SLOT & s = m_Slots[Slot];
        if (s.Link && !s.Gone)
        {
            continue;
        }
        s = SLOT();
        s.Link.reset(new CNetplayLink);
        s.Link->AttachToHub(m_Link);
    }
    UpdateCodeOpen();
}

void CNetplaySession::UpdateCodeOpen()
{
    bool Free = false;
    for (int Slot = 1; Slot <= m_MaxJoiners; Slot++)
    {
        if (m_Slots[Slot].Link && m_Slots[Slot].Link->GetState() == CNetplayLink::State_Listening)
        {
            Free = true;
        }
    }
    m_Link.SetCodeOpen(Free && !m_Started);
}

std::vector<int> CNetplaySession::ConnectedSlots()
{
    std::vector<int> Slots;
    for (int Slot = 1; Slot <= m_MaxJoiners && m_Role == Role_Host; Slot++)
    {
        SLOT & s = m_Slots[Slot];
        if (s.Link && !s.Gone && s.SentConnected && s.Link->GetState() == CNetplayLink::State_Connected)
        {
            Slots.push_back(Slot);
        }
    }
    return Slots;
}

CNetplayLink * CNetplaySession::SlotLink(int Slot)
{
    if (m_Role == Role_Joiner)
    {
        return Slot == 0 ? &m_Link : nullptr;
    }
    if (Slot < 1 || Slot > MaxJoiners || !m_Slots[Slot].Link)
    {
        return nullptr;
    }
    return m_Slots[Slot].Link.get();
}

void CNetplaySession::Kick(int Slot, const std::string & Reason)
{
    CNetplayLink * Link = m_Role == Role_Host ? SlotLink(Slot) : nullptr;
    if (Link != nullptr)
    {
        Link->Close(Reason);
    }
}

std::string CNetplaySession::PeerNickname() const
{
    if (m_Role == Role_Joiner)
    {
        return m_HostNickname;
    }
    std::string Names;
    if (m_Started)
    {
        for (size_t Port = 1; Port < m_PlayerNames.size(); Port++)
        {
            Names += (Names.empty() ? "" : ", ") + m_PlayerNames[Port];
        }
        return Names;
    }
    for (int Slot = 1; Slot <= MaxJoiners; Slot++)
    {
        if (m_Slots[Slot].Link && !m_Slots[Slot].Gone && !m_Slots[Slot].Nickname.empty())
        {
            Names += (Names.empty() ? "" : ", ") + m_Slots[Slot].Nickname;
        }
    }
    return Names;
}

std::string CNetplaySession::PlayerName(int Port) const
{
    if (Port >= 0 && (size_t)Port < m_PlayerNames.size() && !m_PlayerNames[Port].empty())
    {
        return m_PlayerNames[Port];
    }
    return "Player " + std::to_string(Port + 1);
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

size_t CNetplaySession::InputsPerPort(size_t PortCount)
{
    size_t PerPort = PortCount > 1 ? (size_t)MaxInputsPerPacketAll / PortCount : (size_t)MaxInputsPerPacket;
    return PerPort > (size_t)MaxInputsPerPacket ? (size_t)MaxInputsPerPacket : PerPort;
}

void CNetplaySession::EncodeInputPacket(const NetplayInputPacket & Packet, std::vector<uint8_t> & Out)
{
    Out.clear();
    CNetWriter w(Out);
    w.U8(Msg_Input);
    // Inputs per packet are capped (each port, and all ports together) so a
    // packet stays under the link's payload limit
    size_t PortCount = Packet.Ports.size() > (size_t)NetplayInputPacket::MaxPorts ? (size_t)NetplayInputPacket::MaxPorts : Packet.Ports.size();
    size_t PerPort = InputsPerPort(PortCount);
    w.U8((uint8_t)PortCount);
    for (size_t p = 0; p < PortCount; p++)
    {
        const NetplayPortInputs & Port = Packet.Ports[p];
        w.U8((uint8_t)Port.Port);
        w.U64(Port.FirstTick);
        size_t Count = Port.Inputs.size() > PerPort ? PerPort : Port.Inputs.size();
        w.U8((uint8_t)Count);
        for (size_t i = 0; i < Count; i++)
        {
            w.U32(Port.Inputs[i]);
        }
    }
    uint8_t AckMask = 0;
    for (int Port = 0; Port < NetplayInputPacket::MaxPorts; Port++)
    {
        AckMask |= Packet.AckTick[Port] != 0 ? (uint8_t)(1 << Port) : 0;
    }
    w.U8(AckMask);
    for (int Port = 0; Port < NetplayInputPacket::MaxPorts; Port++)
    {
        if ((AckMask & (1 << Port)) != 0)
        {
            w.U64(Packet.AckTick[Port]);
        }
    }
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
    size_t PortCount = r.U8();
    if (PortCount > (size_t)NetplayInputPacket::MaxPorts)
    {
        return false;
    }
    Packet.Ports.resize(PortCount);
    for (size_t p = 0; p < PortCount; p++)
    {
        NetplayPortInputs & Port = Packet.Ports[p];
        Port.Port = r.U8();
        Port.FirstTick = r.U64();
        size_t Count = r.U8();
        Port.Inputs.resize(Count);
        for (size_t i = 0; i < Count; i++)
        {
            Port.Inputs[i] = r.U32();
        }
        if (Port.Port >= NetplayInputPacket::MaxPorts)
        {
            return false;
        }
    }
    uint8_t AckMask = r.U8();
    for (int Port = 0; Port < NetplayInputPacket::MaxPorts; Port++)
    {
        Packet.AckTick[Port] = (AckMask & (1 << Port)) != 0 ? r.U64() : 0;
    }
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
    return m_Role == Role_Host ? PollHostEvent(Out) : PollJoinerEvent(Out);
}

bool CNetplaySession::PollJoinerEvent(Event & Out)
{
    CNetplayLink::State State = m_Link.GetState();
    if (State == CNetplayLink::State_Connected && m_Rejoining && !m_SentRejoin)
    {
        // A returning player says who it is before anything else
        m_SentRejoin = true;
        std::vector<uint8_t> Hello;
        CNetWriter w(Hello);
        w.U8(Msg_Rejoin);
        std::vector<uint8_t> Token = m_RejoinToken;
        Token.resize(RejoinTokenSize);
        w.Bytes(Token.data(), RejoinTokenSize);
        w.U32(m_RejoinCrc1);
        w.U32(m_RejoinCrc2);
        m_Link.SendReliable(Hello);
    }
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
                m_HostNickname = Out.Info.Nickname;
                Out.Kind = Ev_PeerInfo;
                return true;
            }
            break;
        case Msg_Ready:
            Out.Kind = Ev_PeerReady;
            Out.Flag = r.U8() != 0;
            return true;
        case Msg_InputDelay:
            m_InputDelay = r.U8();
            Out.Kind = Ev_InputDelay;
            Out.Value = m_InputDelay;
            return true;
        case Msg_Roster:
        {
            size_t Count = r.U8();
            std::vector<NetplayRosterEntry> Roster;
            for (size_t i = 0; i < Count && !r.Bad(); i++)
            {
                NetplayRosterEntry Entry;
                Entry.Player = r.U8();
                Entry.Nickname = r.Str();
                Entry.Ready = r.U8() != 0;
                Entry.You = r.U8() != 0;
                Roster.push_back(Entry);
            }
            if (!r.Bad())
            {
                m_Roster = Roster;
                Out.Kind = Ev_Roster;
                Out.Roster = Roster;
                return true;
            }
            break;
        }
        case Msg_Start:
        case Msg_RejoinAccept:
        {
            uint32_t Seed = r.U32();
            uint32_t Delay = r.U8();
            int Players = r.U8();
            int Port = r.U8();
            std::vector<std::string> Names;
            for (int i = 0; i < Players && !r.Bad(); i++)
            {
                Names.push_back(r.Str());
            }
            std::vector<uint8_t> Token(RejoinTokenSize);
            r.Bytes(Token.data(), Token.size());
            if (!r.Bad() && Players >= 2 && Players <= MaxPlayers && Port >= 1 && Port < Players && (Type == Msg_Start) != m_Rejoining)
            {
                m_RejoinToken = Token;
                Out.Flag = Type == Msg_RejoinAccept;
                m_Seed = Seed;
                m_InputDelay = Delay;
                m_Players = Players;
                m_LocalPort = Port;
                m_PlayerNames = Names;
                m_Started = true;
                Out.Kind = Ev_Start;
                Out.Value = m_InputDelay;
                Out.Seed = m_Seed;
                return true;
            }
            break;
        }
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

bool CNetplaySession::PollHostEvent(Event & Out)
{
    if (!m_SlotsOpen)
    {
        OpenSlots(); // the lobby called Link().Host... itself
    }
    bool Reopen = false;
    for (int Slot = 1; Slot <= m_MaxJoiners; Slot++)
    {
        SLOT & s = m_Slots[Slot];
        if (!s.Link || s.Gone)
        {
            continue;
        }
        CNetplayLink::State State = s.Link->GetState();
        if (State == CNetplayLink::State_Connected && !s.SentConnected && !m_Started)
        {
            s.SentConnected = true;
            // Catch the new joiner up on the host's side of the lobby
            std::vector<uint8_t> Message;
            if (m_HaveLocalInfo)
            {
                EncodeInfo(m_LocalInfo, Message);
                s.Link->SendReliable(Message);
            }
            Message.clear();
            CNetWriter w(Message);
            w.U8(Msg_InputDelay);
            w.U8((uint8_t)m_InputDelay);
            s.Link->SendReliable(Message);
            if (m_LocalReady)
            {
                Message.clear();
                CNetWriter Ready(Message);
                Ready.U8(Msg_Ready);
                Ready.U8(1);
                s.Link->SendReliable(Message);
            }
            SendRoster();
            UpdateCodeOpen();
            Out = Event();
            Out.Kind = Ev_Connected;
            Out.Slot = Slot;
            return true;
        }
        std::vector<uint8_t> Message;
        while (s.SentConnected && s.Link->PopReliable(Message))
        {
            CNetReader r(Message);
            uint8_t Type = r.U8();
            Out = Event();
            Out.Slot = Slot;
            if (Type == Msg_Info && DecodeInfo(Message, Out.Info))
            {
                s.Nickname = Out.Info.Nickname;
                SendRoster();
                Out.Kind = Ev_PeerInfo;
                return true;
            }
            if (Type == Msg_Ready)
            {
                s.Ready = r.U8() != 0;
                SendRoster();
                Out.Kind = Ev_PeerReady;
                Out.Flag = s.Ready;
                return true;
            }
        }
        if (State == CNetplayLink::State_Closed)
        {
            s.Gone = true;
            Reopen = !m_Started;
            if (s.SentConnected)
            {
                SendRoster();
                Out = Event();
                Out.Kind = Ev_PeerLeft;
                Out.Slot = Slot;
                Out.Text = s.Link->CloseReason();
                if (Reopen && m_Link.GetState() == CNetplayLink::State_Listening)
                {
                    OpenSlots();
                }
                return true;
            }
        }
    }
    if (Reopen && m_Link.GetState() == CNetplayLink::State_Listening)
    {
        OpenSlots(); // a joiner that never finished connecting: free the slot again
    }
    if (m_Link.GetState() == CNetplayLink::State_Closed && !m_SentClosed)
    {
        m_SentClosed = true;
        Out = Event();
        Out.Kind = Ev_Closed;
        Out.Text = m_Link.CloseReason();
        return true;
    }
    return false;
}

void CNetplaySession::SendToJoiners(const std::vector<uint8_t> & Message)
{
    std::vector<int> Slots = ConnectedSlots();
    for (size_t i = 0; i < Slots.size(); i++)
    {
        m_Slots[Slots[i]].Link->SendReliable(Message);
    }
}

void CNetplaySession::SendRoster()
{
    if (m_Role != Role_Host || m_Started)
    {
        return;
    }
    std::vector<int> Slots = ConnectedSlots();
    for (size_t To = 0; To < Slots.size(); To++)
    {
        std::vector<uint8_t> Message;
        CNetWriter w(Message);
        w.U8(Msg_Roster);
        w.U8((uint8_t)(Slots.size() + 1));
        w.U8(1);
        w.Str(m_LocalInfo.Nickname);
        w.U8(m_LocalReady ? 1 : 0);
        w.U8(0);
        for (size_t i = 0; i < Slots.size(); i++)
        {
            const SLOT & s = m_Slots[Slots[i]];
            w.U8((uint8_t)(i + 2));
            w.Str(s.Nickname);
            w.U8(s.Ready ? 1 : 0);
            w.U8(i == To ? 1 : 0);
        }
        m_Slots[Slots[To]].Link->SendReliable(Message);
    }
}

void CNetplaySession::SendInfo(const NetplayPeerInfo & Info)
{
    std::vector<uint8_t> Message;
    EncodeInfo(Info, Message);
    if (m_Role == Role_Joiner)
    {
        m_Link.SendReliable(Message);
        return;
    }
    m_LocalInfo = Info;
    m_HaveLocalInfo = true;
    SendToJoiners(Message);
    SendRoster();
}

void CNetplaySession::SendReady(bool Ready)
{
    std::vector<uint8_t> Message;
    CNetWriter w(Message);
    w.U8(Msg_Ready);
    w.U8(Ready ? 1 : 0);
    if (m_Role == Role_Joiner)
    {
        m_Link.SendReliable(Message);
        return;
    }
    m_LocalReady = Ready;
    SendToJoiners(Message);
    SendRoster();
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
    SendToJoiners(Message);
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

    // Joiners become players 2, 3, 4 in slot order; free slots close
    std::vector<int> Slots = ConnectedSlots();
    m_Players = (int)Slots.size() + 1;
    m_LocalPort = 0;
    m_PlayerNames.assign(1, m_LocalInfo.Nickname);
    m_GamePeers.clear();
    for (size_t i = 0; i < Slots.size(); i++)
    {
        m_PlayerNames.push_back(m_Slots[Slots[i]].Nickname);
        GAME_PEER Peer = {m_Slots[Slots[i]].Link.get(), (int)i + 1, false};
        m_GamePeers.push_back(Peer);
    }
    m_Started = true;
    for (int Slot = 1; Slot <= MaxJoiners; Slot++)
    {
        if (m_Slots[Slot].Link && std::find(Slots.begin(), Slots.end(), Slot) == Slots.end())
        {
            m_Slots[Slot].Link->Close("the game started");
        }
    }
    m_Link.SetCodeOpen(false);
    // Each joiner's token for coming back after being dropped
    m_Tokens.assign(m_Players, std::vector<uint8_t>());
    for (int Port = 1; Port < m_Players; Port++)
    {
        m_Tokens[Port].resize(RejoinTokenSize);
        for (size_t i = 0; i < (size_t)RejoinTokenSize; i += 4)
        {
            uint32_t Word = Random();
            memcpy(&m_Tokens[Port][i], &Word, 4);
        }
    }
    for (size_t i = 0; i < m_GamePeers.size(); i++)
    {
        std::vector<uint8_t> Message;
        WriteStart(Message, Msg_Start, i);
        m_GamePeers[i].Link->SendReliable(Message);
    }
    SendMeshInfo();
}

void CNetplaySession::WriteStart(std::vector<uint8_t> & Message, uint8_t Type, size_t Peer)
{
    CNetWriter w(Message);
    w.U8(Type);
    w.U32(m_Seed);
    w.U8((uint8_t)m_InputDelay);
    w.U8((uint8_t)m_Players);
    w.U8((uint8_t)m_GamePeers[Peer].Port);
    for (int Port = 0; Port < m_Players; Port++)
    {
        w.Str(m_PlayerNames[Port]);
    }
    w.Bytes(m_Tokens[m_GamePeers[Peer].Port].data(), RejoinTokenSize);
}

void CNetplaySession::SetRejoin(const std::vector<uint8_t> & Token, uint32_t RomCrc1, uint32_t RomCrc2)
{
    m_Rejoining = true;
    m_RejoinToken = Token;
    m_RejoinCrc1 = RomCrc1;
    m_RejoinCrc2 = RomCrc2;
}

bool CNetplaySession::PollRejoin(size_t & Peer)
{
    if (m_Role != Role_Host || !m_Started)
    {
        return false;
    }
    bool Waiting = false;
    for (size_t i = 0; i < m_GamePeers.size(); i++)
    {
        Waiting = Waiting || m_GamePeers[i].Dropped;
    }
    if (!Waiting)
    {
        if (m_RejoinLink)
        {
            m_RejoinLink->Close("nobody is missing");
            m_RejoinLink.reset();
            m_Link.SetCodeOpen(false);
        }
        return false;
    }
    if (!m_RejoinLink || m_RejoinLink->GetState() == CNetplayLink::State_Closed)
    {
        // Listen on the hub's port again; the connect code works again too
        m_RejoinLink.reset(new CNetplayLink);
        m_RejoinLink->AttachToHub(m_Link);
        m_RejoinSinceUs = 0;
        m_Link.SetCodeOpen(true);
        return false;
    }
    if (m_RejoinLink->GetState() != CNetplayLink::State_Connected)
    {
        return false;
    }
    double Now = CNetplayLink::NowUs();
    if (m_RejoinSinceUs == 0)
    {
        m_RejoinSinceUs = Now;
        m_Link.SetCodeOpen(false);
    }
    std::vector<uint8_t> Message;
    if (!m_RejoinLink->PopReliable(Message))
    {
        if (Now - m_RejoinSinceUs > 5000000)
        {
            NetplayLog("rejoin: someone connected and sent no token for 5 s, turned away");
            m_RejoinLink->Close("this match is running; only a player who dropped out of it can come back");
        }
        return false;
    }
    CNetReader r(Message);
    uint8_t Type = r.U8();
    uint8_t Token[RejoinTokenSize] = {0};
    r.Bytes(Token, sizeof(Token));
    uint32_t Crc1 = r.U32(), Crc2 = r.U32();
    size_t Found = m_GamePeers.size();
    for (size_t i = 0; i < m_GamePeers.size() && Type == Msg_Rejoin && !r.Bad(); i++)
    {
        // (every byte is compared whatever the result, so the time taken
        // tells a guesser nothing)
        const std::vector<uint8_t> & Mine = m_Tokens[m_GamePeers[i].Port];
        uint8_t Diff = Mine.size() == sizeof(Token) ? 0 : 1;
        for (size_t b = 0; b < sizeof(Token) && b < Mine.size(); b++)
        {
            Diff |= (uint8_t)(Mine[b] ^ Token[b]);
        }
        if (Diff == 0 && m_GamePeers[i].Dropped)
        {
            Found = i;
        }
    }
    if (Found == m_GamePeers.size())
    {
        NetplayLog("rejoin: turned someone away (no dropped player has that token)");
        m_RejoinLink->Close("this match is running; only a player who dropped out of it can come back");
        return false;
    }
    if (Crc1 != m_LocalInfo.RomCrc1 || Crc2 != m_LocalInfo.RomCrc2)
    {
        NetplayLog("rejoin: player %d came back with a different ROM, turned away", m_GamePeers[Found].Port + 1);
        m_RejoinLink->Close("your ROM is not the one this match is played with");
        return false;
    }
    // Back in: the port gets the new link (the old one stays closed)
    m_RejoinLinks.push_back(std::move(m_RejoinLink));
    m_GamePeers[Found].Link = m_RejoinLinks.back().get();
    m_GamePeers[Found].Dropped = false;
    std::vector<uint8_t> Accept;
    WriteStart(Accept, Msg_RejoinAccept, Found);
    m_GamePeers[Found].Link->SendReliable(Accept);
    NetplayLog("rejoin: player %d (%s) is connected again", m_GamePeers[Found].Port + 1, m_PlayerNames[m_GamePeers[Found].Port].c_str());
    Peer = Found;
    return true;
}

void CNetplaySession::BeginStateSend(size_t Peer, uint64_t Tick, uint64_t Hash, const uint32_t Words[4], uint32_t Extra, const std::vector<uint8_t> & Data)
{
    if (m_Role != Role_Host || Peer >= m_GamePeers.size())
    {
        return;
    }
    for (size_t i = 0; i < m_StateSends.size(); i++)
    {
        if (m_StateSends[i].Peer == Peer)
        {
            m_StateSends.erase(m_StateSends.begin() + i);
            break;
        }
    }
    std::vector<uint8_t> Message;
    CNetWriter w(Message);
    w.U8(Msg_StateBegin);
    w.U64(Tick);
    w.U64(Hash);
    for (int i = 0; i < 4; i++)
    {
        w.U32(Words[i]);
    }
    w.U32(Extra);
    w.U32((uint32_t)Data.size());
    w.U64(HashBytes(Data.data(), Data.size()));
    m_GamePeers[Peer].Link->SendReliable(Message);
    m_StateSends.push_back(STATE_SEND());
    m_StateSends.back().Peer = Peer;
    m_StateSends.back().Data = Data;
}

bool CNetplaySession::StateSendPending(size_t Peer) const
{
    for (size_t i = 0; i < m_StateSends.size(); i++)
    {
        if (m_StateSends[i].Peer == Peer)
        {
            return true;
        }
    }
    return false;
}

void CNetplaySession::SendStateChunks()
{
    // At most this much per call (one tick), and nothing while the link
    // still has that many reliable packets on their way: the game's own
    // packets share the connection
    const int ChunksPerCall = 8;
    const size_t MostPending = 24;
    for (size_t i = 0; i < m_StateSends.size();)
    {
        STATE_SEND & Send = m_StateSends[i];
        CNetplayLink & Link = *m_GamePeers[Send.Peer].Link;
        if (Link.GetState() != CNetplayLink::State_Connected)
        {
            m_StateSends.erase(m_StateSends.begin() + i);
            continue;
        }
        for (int n = 0; n < ChunksPerCall && Send.Offset < Send.Data.size() && Link.ReliablePending() < MostPending; n++)
        {
            size_t Size = (std::min)(Send.Data.size() - Send.Offset, (size_t)SaveChunkSize);
            std::vector<uint8_t> Message;
            CNetWriter w(Message);
            w.U8(Msg_StateChunk);
            w.U32((uint32_t)Send.Offset);
            w.Bytes(&Send.Data[Send.Offset], Size);
            Link.SendReliable(Message);
            Send.Offset += Size;
        }
        if (Send.Offset >= Send.Data.size())
        {
            std::vector<uint8_t> Message;
            CNetWriter w(Message);
            w.U8(Msg_StateEnd);
            Link.SendReliable(Message);
            m_StateSends.erase(m_StateSends.begin() + i);
            continue;
        }
        i++;
    }
}

bool CNetplaySession::ReceiveState(uint64_t & Tick, uint64_t & Hash, uint32_t Words[4], uint32_t & Extra, std::vector<uint8_t> & Data, int TimeoutMs, std::string & Error, bool (*Progress)(void *, int),
                                   void * Context)
{
    double Deadline = CNetplayLink::NowUs() + TimeoutMs * 1000.0;
    std::vector<uint8_t> Message;
    while (!m_StateDone)
    {
        while (!m_StateDone && m_Link.PopReliable(Message))
        {
            HandleGameReliable(Message);
        }
        if (m_StateDone)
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
            Error = "The game did not arrive from the host in time.";
            return false;
        }
        int Percent = m_StateImage.empty() ? 0 : (int)(m_StateGot * 100 / m_StateImage.size());
        if (Progress != nullptr && !Progress(Context, Percent))
        {
            Error = "Stopped.";
            return false;
        }
        m_Link.WaitForMessage(20);
    }
    if (HashBytes(m_StateImage.data(), m_StateImage.size()) != m_StateBytesHash)
    {
        Error = "The game arrived damaged from the host.";
        return false;
    }
    Tick = m_StateTick;
    Hash = m_StateHash;
    memcpy(Words, m_StateWords, sizeof(m_StateWords));
    Extra = m_StateExtra;
    Data.swap(m_StateImage);
    return true;
}

void CNetplaySession::SendMeshInfo()
{
    const char * Mesh = getenv("PJ64_NETPLAY_MESH");
    if (m_GamePeers.size() < 2 || (Mesh != nullptr && Mesh[0] == '0'))
    {
        return;
    }
    // One key per pair of joiners who both reach this host directly; their
    // address is the one this host sees (their router's outside port, which
    // the other joiner's packets can reach once both have sent)
    std::random_device Random;
    size_t Count = m_GamePeers.size();
    std::vector<std::vector<uint8_t>> Keys(Count * Count);
    for (size_t a = 0; a < Count; a++)
    {
        for (size_t b = a + 1; b < Count; b++)
        {
            std::vector<uint8_t> Key(32);
            for (size_t i = 0; i < Key.size(); i += 4)
            {
                uint32_t Word = Random();
                memcpy(&Key[i], &Word, 4);
            }
            Keys[a * Count + b] = Keys[b * Count + a] = Key;
        }
    }
    int Offered = 0;
    for (size_t a = 0; a < Count; a++)
    {
        CNetplayLink & Link = *m_GamePeers[a].Link;
        if (Link.Relayed())
        {
            continue;
        }
        std::vector<uint8_t> Message;
        CNetWriter w(Message);
        w.U8(Msg_Mesh);
        std::vector<size_t> Others;
        for (size_t b = 0; b < Count; b++)
        {
            if (b != a && !m_GamePeers[b].Link->Relayed() && m_GamePeers[b].Link->PeerAddress().Valid())
            {
                Others.push_back(b);
            }
        }
        w.U8((uint8_t)Others.size());
        for (size_t i = 0; i < Others.size(); i++)
        {
            size_t b = Others[i];
            NetAddress Address = m_GamePeers[b].Link->PeerAddress();
            w.U8((uint8_t)m_GamePeers[b].Port);
            w.U32(Address.Ip);
            w.U16(Address.Port);
            w.Bytes(Keys[a * Count + b].data(), 32);
        }
        if (!Others.empty())
        {
            Link.SendReliable(Message);
            Offered += 1;
        }
    }
    NetplayLog("link: %d players can send each other their inputs directly", Offered);
}

void CNetplaySession::SendMeshFor(size_t Peer)
{
    const char * Mesh = getenv("PJ64_NETPLAY_MESH");
    if (m_GamePeers.size() < 2 || (Mesh != nullptr && Mesh[0] == '0') || m_GamePeers[Peer].Link->Relayed() || !m_GamePeers[Peer].Link->PeerAddress().Valid())
    {
        return;
    }
    // The player who came back has a new address and never had the old
    // keys' counters: a new key with every other joiner it can reach
    std::random_device Random;
    std::vector<uint8_t> ForBack;
    CNetWriter Back(ForBack);
    Back.U8(Msg_Mesh);
    size_t CountAt = ForBack.size();
    Back.U8(0);
    int Count = 0;
    NetAddress Address = m_GamePeers[Peer].Link->PeerAddress();
    for (size_t b = 0; b < m_GamePeers.size(); b++)
    {
        CNetplayLink & Link = *m_GamePeers[b].Link;
        if (b == Peer || m_GamePeers[b].Dropped || Link.Relayed() || !Link.PeerAddress().Valid() || Link.GetState() != CNetplayLink::State_Connected)
        {
            continue;
        }
        uint8_t Key[32];
        for (size_t i = 0; i < sizeof(Key); i += 4)
        {
            uint32_t Word = Random();
            memcpy(&Key[i], &Word, 4);
        }
        Back.U8((uint8_t)m_GamePeers[b].Port);
        Back.U32(Link.PeerAddress().Ip);
        Back.U16(Link.PeerAddress().Port);
        Back.Bytes(Key, 32);
        std::vector<uint8_t> Message;
        CNetWriter w(Message);
        w.U8(Msg_MeshPeer);
        w.U8((uint8_t)m_GamePeers[Peer].Port);
        w.U32(Address.Ip);
        w.U16(Address.Port);
        w.Bytes(Key, 32);
        Link.SendReliable(Message);
        Count++;
    }
    if (Count != 0)
    {
        ForBack[CountAt] = (uint8_t)Count;
        m_GamePeers[Peer].Link->SendReliable(ForBack);
    }
    NetplayLog("link: the player who came back can send inputs directly to %d others", Count);
}

void CNetplaySession::SendMesh(size_t Index, const std::vector<uint8_t> & Plain)
{
    if (Index >= m_Mesh.size())
    {
        return;
    }
    MESH_PEER & Peer = m_Mesh[Index];
    std::vector<uint8_t> Packet;
    CNetplayDtls::SealMesh(Peer.Key, m_LocalPort, Peer.Port, ++Peer.SendSeq, Plain, Packet);
    m_Link.SendMesh(Peer.Address, Packet);
}

bool CNetplaySession::ReceiveMesh(int & FromPort, std::vector<uint8_t> & Plain)
{
    std::vector<uint8_t> Packet;
    while (m_Link.PopMesh(Packet))
    {
        int From = 0, To = 0;
        uint64_t Seq = 0;
        if (!CNetplayDtls::MeshHeader(Packet.data(), Packet.size(), From, To, Seq) || To != m_LocalPort)
        {
            continue;
        }
        for (size_t i = 0; i < m_Mesh.size(); i++)
        {
            if (m_Mesh[i].Port == From && CNetplayDtls::OpenMesh(m_Mesh[i].Key, Packet.data(), Packet.size(), Plain))
            {
                m_Mesh[i].Received += 1;
                FromPort = From;
                return true;
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Game
// ---------------------------------------------------------------------------

void CNetplaySession::SendSave(const std::vector<uint8_t> & Image)
{
    std::vector<std::vector<uint8_t>> Messages;
    {
        std::vector<uint8_t> Message;
        CNetWriter w(Message);
        w.U8(Msg_SaveBegin);
        w.U32((uint32_t)Image.size());
        w.U64(HashBytes(Image.data(), Image.size()));
        Messages.push_back(Message);
    }
    for (size_t Offset = 0; Offset < Image.size(); Offset += SaveChunkSize)
    {
        size_t Size = Image.size() - Offset < (size_t)SaveChunkSize ? Image.size() - Offset : (size_t)SaveChunkSize;
        std::vector<uint8_t> Message;
        CNetWriter w(Message);
        w.U8(Msg_SaveChunk);
        w.U32((uint32_t)Offset);
        w.Bytes(&Image[Offset], Size);
        Messages.push_back(Message);
    }
    {
        std::vector<uint8_t> Message;
        CNetWriter w(Message);
        w.U8(Msg_SaveEnd);
        Messages.push_back(Message);
    }
    for (size_t Peer = 0; Peer < m_GamePeers.size(); Peer++)
    {
        for (size_t i = 0; i < Messages.size(); i++)
        {
            m_GamePeers[Peer].Link->SendReliable(Messages[i]);
        }
    }
}

void CNetplaySession::HandleGameReliable(const std::vector<uint8_t> & Message)
{
    if (m_Role != Role_Joiner)
    {
        return;
    }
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
            // Written so it can't wrap around on 32-bit builds
            if (!r.Bad() && Offset <= m_SaveImage.size() && Size <= m_SaveImage.size() - Offset)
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
    case Msg_StateBegin:
    {
        m_StateTick = r.U64();
        m_StateHash = r.U64();
        for (int i = 0; i < 4; i++)
        {
            m_StateWords[i] = r.U32();
        }
        m_StateExtra = r.U32();
        uint32_t Size = r.U32();
        m_StateBytesHash = r.U64();
        if (!r.Bad() && m_Rejoining && Size <= MaxStateSize)
        {
            m_StateBegun = true;
            m_StateDone = false;
            m_StateGot = 0;
            m_StateImage.assign(Size, 0);
        }
        break;
    }
    case Msg_StateChunk:
        if (m_StateBegun)
        {
            uint32_t Offset = r.U32();
            size_t Size = r.Remaining();
            // Written so it can't wrap around on 32-bit builds
            if (!r.Bad() && Offset <= m_StateImage.size() && Size <= m_StateImage.size() - Offset)
            {
                r.Bytes(&m_StateImage[Offset], Size);
                m_StateGot += Size;
            }
        }
        break;
    case Msg_StateEnd:
        if (m_StateBegun)
        {
            m_StateDone = true;
        }
        break;
    case Msg_Mesh:
    {
        int Count = r.U8();
        std::vector<MESH_PEER> Mesh;
        for (int i = 0; i < Count && !r.Bad(); i++)
        {
            MESH_PEER Peer;
            Peer.Port = r.U8();
            Peer.Address.Ip = r.U32();
            Peer.Address.Port = r.U16();
            r.Bytes(Peer.Key, sizeof(Peer.Key));
            if (!r.Bad() && Peer.Port > 0 && Peer.Port < m_Players && Peer.Port != m_LocalPort)
            {
                Mesh.push_back(Peer);
            }
        }
        if (!r.Bad() && m_Mesh.empty() && !Mesh.empty())
        {
            m_Mesh = Mesh;
            m_Link.SetMeshOpen(true);
            NetplayLog("link: sending inputs straight to %d other players too", (int)m_Mesh.size());
        }
        break;
    }
    case Msg_MeshPeer:
    {
        MESH_PEER Peer;
        Peer.Port = r.U8();
        Peer.Address.Ip = r.U32();
        Peer.Address.Port = r.U16();
        r.Bytes(Peer.Key, sizeof(Peer.Key));
        if (!r.Bad() && Peer.Port > 0 && Peer.Port < m_Players && Peer.Port != m_LocalPort)
        {
            bool Known = false;
            for (size_t i = 0; i < m_Mesh.size(); i++)
            {
                if (m_Mesh[i].Port == Peer.Port)
                {
                    m_Mesh[i] = Peer;
                    Known = true;
                }
            }
            if (!Known)
            {
                m_Mesh.push_back(Peer);
            }
            m_Link.SetMeshOpen(true);
            NetplayLog("link: new direct link to player %d (they came back)", Peer.Port + 1);
        }
        break;
    }
    case Msg_PlayerLeft:
    {
        int Port = r.U8();
        if (!r.Bad() && Port > 0 && Port < m_Players)
        {
            m_PlayersLeft.push_back(Port);
        }
        break;
    }
    case Msg_PlayerBack:
    {
        int Port = r.U8();
        if (!r.Bad() && Port > 0 && Port < m_Players)
        {
            m_PlayersBack.push_back(Port);
        }
        break;
    }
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

void CNetplaySession::SendInputPacket(size_t Peer, const NetplayInputPacket & Packet)
{
    if (Peer >= m_GamePeers.size())
    {
        return;
    }
    std::vector<uint8_t> Message;
    EncodeInputPacket(Packet, Message);
    m_GamePeers[Peer].Link->SendUnreliable(Message);
}

bool CNetplaySession::ReceiveInputPacket(size_t & Peer, NetplayInputPacket & Packet)
{
    std::vector<uint8_t> Message;
    size_t Count = m_GamePeers.size();
    for (size_t k = 0; k < Count; k++)
    {
        size_t Index = (m_NextPeer + k) % Count;
        CNetplayLink & Link = *m_GamePeers[Index].Link;
        while (Link.PopReliable(Message))
        {
            HandleGameReliable(Message);
        }
        while (Link.PopUnreliable(Message))
        {
            if (DecodeInputPacket(Message, Packet))
            {
                Peer = Index;
                m_NextPeer = Index + 1;
                return true;
            }
        }
    }
    return false;
}

bool CNetplaySession::WaitForMessage(int TimeoutMs)
{
    if (m_GamePeers.size() == 1)
    {
        return m_GamePeers[0].Link->WaitForMessage(TimeoutMs);
    }
    double Deadline = CNetplayLink::NowUs() + TimeoutMs * 1000.0;
    for (;;)
    {
        for (size_t i = 0; i < m_GamePeers.size(); i++)
        {
            if (m_GamePeers[i].Link->WaitForMessage(0))
            {
                return true;
            }
        }
        if (CNetplayLink::NowUs() >= Deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
}

bool CNetplaySession::PeerLinkClosed(size_t Peer, std::string & Why)
{
    if (Peer >= m_GamePeers.size() || m_GamePeers[Peer].Link->GetState() != CNetplayLink::State_Closed)
    {
        return false;
    }
    Why = m_GamePeers[Peer].Link->CloseReason();
    return true;
}

void CNetplaySession::DropPeer(size_t Peer, const std::string & Reason, bool Tell)
{
    if (m_Role != Role_Host || Peer >= m_GamePeers.size())
    {
        return;
    }
    m_GamePeers[Peer].Link->Close(Reason);
    m_GamePeers[Peer].Dropped = true;
    if (!Tell)
    {
        return;
    }
    std::vector<uint8_t> Message;
    CNetWriter w(Message);
    w.U8(Msg_PlayerLeft);
    w.U8((uint8_t)m_GamePeers[Peer].Port);
    for (size_t i = 0; i < m_GamePeers.size(); i++)
    {
        if (i != Peer && m_GamePeers[i].Link->GetState() == CNetplayLink::State_Connected)
        {
            m_GamePeers[i].Link->SendReliable(Message);
        }
    }
}

void CNetplaySession::SendPlayerBack(size_t Peer)
{
    if (m_Role != Role_Host || Peer >= m_GamePeers.size())
    {
        return;
    }
    std::vector<uint8_t> Message;
    CNetWriter w(Message);
    w.U8(Msg_PlayerBack);
    w.U8((uint8_t)m_GamePeers[Peer].Port);
    for (size_t i = 0; i < m_GamePeers.size(); i++)
    {
        if (!m_GamePeers[i].Dropped && m_GamePeers[i].Link->GetState() == CNetplayLink::State_Connected)
        {
            m_GamePeers[i].Link->SendReliable(Message);
        }
    }
    SendMeshFor(Peer);
}

bool CNetplaySession::TakePlayerBack(int & Port)
{
    if (m_PlayersBack.empty())
    {
        return false;
    }
    Port = m_PlayersBack.front();
    m_PlayersBack.erase(m_PlayersBack.begin());
    return true;
}

bool CNetplaySession::TakePlayerLeft(int & Port)
{
    if (m_PlayersLeft.empty())
    {
        return false;
    }
    Port = m_PlayersLeft.front();
    m_PlayersLeft.erase(m_PlayersLeft.begin());
    return true;
}

bool CNetplaySession::PeerClosed(std::string & Why)
{
    for (size_t i = 0; i < m_GamePeers.size(); i++)
    {
        if (m_GamePeers[i].Link->GetState() == CNetplayLink::State_Closed)
        {
            Why = m_GamePeers[i].Link->CloseReason();
            if (m_Players > 2)
            {
                Why = PlayerName(m_GamePeers[i].Port) + ": " + Why;
            }
            return true;
        }
    }
    return false;
}
