#include "stdafx.h"

#include "NetplayLink.h"
#include "NetplayMatch.h"
#include "NetplayWire.h"
#include <algorithm>
#include <chrono>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

namespace
{
const double HelloIntervalUs = 200000;
const double PingIntervalUs = 250000;
const double MinResendUs = 60000;
const size_t MaxInFlight = 64;
const size_t MaxQueuedIn = 4096; // unreliable packets nobody reads are dropped past this
const double DefaultTimeoutMs = 10000;
} // namespace

double CNetplayLink::NowUs()
{
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

CNetplayLink::CNetplayLink() :
    m_StopThread(false),
    m_Sock(&m_Socket),
    m_Hub(nullptr),
    m_CodeOpen(true),
    m_State(State_Idle),
    m_SessionId(0),
    m_SecuringSinceUs(0),
    m_UseServer(false),
    m_LastServerUs(0),
    m_ServerAskedUs(0),
    m_Registered(false),
    m_LastPunchUs(0),
    m_RelayToken(0),
    m_Relay(false),
    m_InRelay(false),
    m_ForceRelay(false),
    m_HideAddress(false),
    m_RelayOnly(false),
    m_FoundUs(0),
    m_TriedRelay(false),
    m_LastHealthUs(0),
    m_LongestSilenceUs(0),
    m_Resends(0),
    m_LastHeardUs(0),
    m_LastHelloUs(0),
    m_LastPingUs(0),
    m_RttMs(0),
    m_TimeoutMs(DefaultTimeoutMs),
    m_NextSendSeq(1),
    m_NextRecvSeq(1),
    m_SimLagMs(0),
    m_SimJitterMs(0),
    m_SimLossPercent(0),
    m_SimRandom(12345),
    m_SpikeEveryUs(0),
    m_SpikeHoldUs(0),
    m_SpikeDropUs(0),
    m_SimStartUs(NowUs()),
    m_SimMute(false)
{
    const char * Force = getenv("PJ64_NETPLAY_FORCE_RELAY");
    m_ForceRelay = Force != nullptr && Force[0] == '1';
    const char * Sim = getenv("PJ64_NETPLAY_SIM");
    if (Sim != nullptr && Sim[0] != '\0')
    {
        double Lag = 0, Jitter = 0, Loss = 0, Every = 0, Hold = 0, Drop = 0;
        if (sscanf(Sim, "%lf,%lf,%lf,%lf,%lf,%lf", &Lag, &Jitter, &Loss, &Every, &Hold, &Drop) >= 1)
        {
            SetSimulation(Lag, Jitter, Loss);
            SetSpikes(Every, Hold, Drop);
        }
    }
}

void CNetplayLink::SetSpikes(double EverySec, double HoldMs, double DropMs)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_SpikeEveryUs = EverySec > 0 ? EverySec * 1000000.0 : 0;
    m_SpikeHoldUs = HoldMs > 0 ? HoldMs * 1000.0 : 0;
    m_SpikeDropUs = DropMs > 0 ? DropMs * 1000.0 : 0;
    m_SimStartUs = NowUs();
}

void CNetplayLink::SetMute(bool Mute)
{
    m_SimMute = Mute;
}

bool CNetplayLink::Muted() const
{
    return m_SimMute || (m_Hub != nullptr && m_Hub->m_SimMute);
}

void CNetplayLink::SetSimulation(double LagMs, double JitterMs, double LossPercent)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_SimLagMs = LagMs < 0 ? 0 : LagMs;
    m_SimJitterMs = JitterMs < 0 ? 0 : JitterMs;
    m_SimLossPercent = LossPercent < 0 ? 0 : LossPercent;
}

CNetplayLink::~CNetplayLink()
{
    Close("closed");
    Stop();
    if (m_Hub != nullptr)
    {
        std::lock_guard<std::recursive_mutex> HubGuard(m_Hub->m_Lock);
        std::vector<CNetplayLink *> & Siblings = m_Hub->m_Children;
        Siblings.erase(std::remove(Siblings.begin(), Siblings.end(), this), Siblings.end());
    }
    else
    {
        // Children left attached (they should have been closed first) must
        // not use this socket any more
        std::vector<CNetplayLink *> Children;
        {
            std::lock_guard<std::recursive_mutex> Guard(m_Lock);
            Children.swap(m_Children);
        }
        for (size_t i = 0; i < Children.size(); i++)
        {
            Children[i]->Close("The host closed the lobby.");
            std::lock_guard<std::recursive_mutex> ChildGuard(Children[i]->m_Lock);
            Children[i]->m_Hub = nullptr;
            Children[i]->m_Sock = &Children[i]->m_Socket;
        }
    }
}

void CNetplayLink::WaitForPackets()
{
    if (m_Hub != nullptr)
    {
        // The hub receives for its children
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return;
    }
    m_Socket.Wait(2);
}

bool CNetplayLink::AttachToHub(CNetplayLink & Hub)
{
    Stop();
    std::lock_guard<std::recursive_mutex> HubGuard(Hub.m_Lock);
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (Hub.m_State != State_Listening || Hub.m_Hub != nullptr)
    {
        m_State = State_Closed;
        m_CloseReason = "The lobby is closed.";
        return false;
    }
    m_Hub = &Hub;
    m_Sock = &Hub.m_Socket;
    m_Dtls.reset();
    m_ExpectedFingerprint.clear();
    m_UseServer = Hub.m_UseServer;
    m_Server = Hub.m_Server;
    m_Code = Hub.m_Code;
    m_HideAddress = Hub.m_HideAddress;
    m_ServerProblem.clear();
    m_Registered = false;
    m_Introduced = Hub.m_Introduced;
    m_Candidates.clear();
    m_RelayToken = 0;
    m_Relay = false;
    m_RelayOnly = false;
    if (Hub.m_Dtls)
    {
        // The same key as the hub, whose fingerprint the server hands out
        m_Dtls.reset(new CNetplayDtls);
        std::string Error;
        if (!m_Dtls->PrepareLike(*Hub.m_Dtls, Error))
        {
            m_State = State_Closed;
            m_CloseReason = "Could not share the key for the secure connection: " + Error;
            return false;
        }
    }
    m_State = State_Listening;
    m_LastHeardUs = NowUs();
    Hub.m_Children.push_back(this);
    Start();
    return true;
}

void CNetplayLink::SetCodeOpen(bool Open)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (Open == m_CodeOpen)
    {
        return;
    }
    m_CodeOpen = Open;
    if (!Open && m_UseServer && m_Registered)
    {
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Unregister);
        w.U16(NetplayMatch::Version);
        w.Str(m_Code);
        SendDatagramTo(m_Server, Packet.data(), Packet.size());
        m_Registered = false;
        NetplayLog("link: connect code %s closed (lobby full or game started)", m_Code.c_str());
    }
    else if (Open)
    {
        m_LastServerUs = 0; // register again now, asking for the same code
        m_ServerAskedUs = 0;
    }
}

bool CNetplayLink::IsHub()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return !m_Children.empty();
}

void CNetplayLink::Inject(const NetAddress & From, const uint8_t * Data, size_t Size)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (m_State == State_Closed || m_State == State_Idle)
    {
        return;
    }
    HandlePacket(From, Data, Size);
}

bool CNetplayLink::DispatchToChild(const NetAddress & From, const uint8_t * Data, size_t Size)
{
    const uint8_t * Inner = Data;
    size_t InnerSize = Size;
    uint32_t Token = 0;
    bool Relayed = false;
    if (NetplayMatch::IsMatchPacket(Data, Size))
    {
        if (!m_UseServer || From != m_Server || Data[0] != NetplayMatch::Pkt_Relay)
        {
            return false; // the hub's own talk with the server
        }
        CNetReader r(Data, Size);
        r.U8();
        r.U16();
        Token = r.U32();
        if (r.Bad() || Token == 0)
        {
            return true;
        }
        Relayed = true;
        Inner = Data + 7;
        InnerSize = Size - 7;
    }
    bool Dtls = CNetplayDtls::IsDtlsRecord(Inner, InnerSize);
    bool Hello = !Dtls && InnerSize >= 5 && Inner[0] == Pkt_Hello;
    uint32_t SessionId = !Dtls && InnerSize >= 5 ? (uint32_t)Inner[1] | ((uint32_t)Inner[2] << 8) | ((uint32_t)Inner[3] << 16) | ((uint32_t)Inner[4] << 24) : 0;

    CNetplayLink * Target = nullptr;
    // A child already talking to this player: by the path it uses, or (for
    // a hello down the other path) by the joiner's session id
    for (size_t i = 0; i < m_Children.size() && Target == nullptr; i++)
    {
        CNetplayLink * Child = m_Children[i];
        std::lock_guard<std::recursive_mutex> ChildGuard(Child->m_Lock);
        if (Child->m_State != State_Securing && Child->m_State != State_Connected)
        {
            continue;
        }
        bool SamePath = Relayed ? (Child->m_Relay && Child->m_RelayToken == Token) : (!Child->m_Relay && Child->m_Peer == From);
        if (SamePath || (!Dtls && SessionId != 0 && SessionId == Child->m_SessionId))
        {
            Target = Child;
        }
    }
    // A new joiner's hello goes to the first free slot
    for (size_t i = 0; i < m_Children.size() && Target == nullptr && Hello; i++)
    {
        CNetplayLink * Child = m_Children[i];
        std::lock_guard<std::recursive_mutex> ChildGuard(Child->m_Lock);
        if (Child->m_State == State_Listening)
        {
            Target = Child;
        }
    }
    if (Target != nullptr)
    {
        Target->Inject(From, Data, Size);
        return true;
    }
    if (Hello && !(m_HideAddress && m_UseServer && !Relayed))
    {
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        if (Relayed)
        {
            w.U8(NetplayMatch::Pkt_Relay);
            w.U16(NetplayMatch::Version);
            w.U32(Token);
        }
        w.U8(Pkt_Busy);
        w.U32(SessionId);
        w.Str("This lobby is full.");
        m_Sock->SendTo(From, Packet.data(), Packet.size());
    }
    return true;
}

void CNetplayLink::Start()
{
    Stop();
    m_StopThread = false;
    m_Thread = std::thread(&CNetplayLink::ThreadMain, this);
}

void CNetplayLink::Stop()
{
    m_StopThread = true;
    if (m_Thread.joinable() && m_Thread.get_id() != std::this_thread::get_id())
    {
        m_Thread.join();
    }
}

void CNetplayLink::ThreadMain()
{
    while (!m_StopThread)
    {
        // Wait outside the lock so senders are never held up by the receiver
        WaitForPackets();
        std::lock_guard<std::recursive_mutex> Guard(m_Lock);
        if (m_State == State_Closed || m_State == State_Idle)
        {
            break;
        }
        PollLocked(NowUs());
    }
}

bool CNetplayLink::Host(uint16_t Port)
{
    Stop();
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (!m_Socket.Open(Port))
    {
        m_State = State_Closed;
        m_CloseReason = "Could not open port " + std::to_string(Port) + ": " + m_Socket.LastError();
        return false;
    }
    m_Dtls.reset();
    m_ExpectedFingerprint.clear();
    m_UseServer = false;
    m_Code.clear();
    m_ServerProblem.clear();
    m_Registered = false;
    m_Introduced.clear();
    m_Candidates.clear();
    m_RelayToken = 0;
    m_Relay = false;
    m_RelayOnly = false;
    m_State = State_Listening;
    m_LastHeardUs = NowUs();
    NetplayLog("link: hosting on UDP port %u", (unsigned)m_Socket.LocalPort());
    Start();
    return true;
}

bool CNetplayLink::Join(const NetAddress & HostAddress)
{
    Stop();
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (!m_Socket.Open(0))
    {
        m_State = State_Closed;
        m_CloseReason = "Could not open a network port: " + m_Socket.LastError();
        return false;
    }
    m_Peer = HostAddress;
    m_Dtls.reset();
    m_ExpectedFingerprint.clear();
    m_UseServer = false;
    m_Code.clear();
    m_ServerProblem.clear();
    m_Registered = false;
    m_Introduced.clear();
    m_Candidates.clear();
    m_RelayToken = 0;
    m_Relay = false;
    m_RelayOnly = false;
    if (HostAddress.Valid())
    {
        m_Candidates.push_back(HostAddress);
    }
    srand((unsigned)time(nullptr) ^ (unsigned)(NowUs()));
    m_SessionId = ((uint32_t)rand() << 16) ^ (uint32_t)rand() ^ (uint32_t)NowUs();
    if (m_SessionId == 0)
    {
        m_SessionId = 1;
    }
    m_State = State_Connecting;
    m_LastHeardUs = NowUs();
    m_LastHelloUs = 0;
    m_TriedRelay = false;
    if (HostAddress.Valid())
    {
        NetplayLog("link: joining by address %s", HostAddress.ToString().c_str());
    }
    Start();
    return true;
}

bool CNetplayLink::HostWithCode(uint16_t Port, const NetAddress & Server, const std::string & PreferredCode)
{
    if (!Host(Port))
    {
        return false;
    }
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_Code = PreferredCode;
    m_UseServer = true;
    m_Server = Server;
    m_LastServerUs = 0;
    m_ServerAskedUs = 0;
    NetplayLog("link: asking the connect-code server for a code%s", m_HideAddress ? " (hide my address on)" : "");
    m_Dtls.reset(new CNetplayDtls);
    std::string Error;
    if (!m_Dtls->Prepare(Error))
    {
        CloseLocked("Could not make a key for the secure connection: " + Error, false);
        return false;
    }
    return true;
}

bool CNetplayLink::JoinWithCode(const NetAddress & Server, const std::string & Code)
{
    if (!Join(NetAddress()))
    {
        return false;
    }
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_Candidates.clear(); // until the server names the host
    m_UseServer = true;
    m_Server = Server;
    m_Code = Code;
    m_LastServerUs = 0;
    NetplayLog("link: joining with code %s%s", Code.c_str(), m_HideAddress ? " (hide my address on)" : "");
    m_Dtls.reset(new CNetplayDtls);
    std::string Error;
    if (!m_Dtls->Prepare(Error))
    {
        CloseLocked("Could not make a key for the secure connection: " + Error, false);
        return false;
    }
    return true;
}

void CNetplayLink::SetHideAddress(bool Hide)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_HideAddress = Hide;
}

std::string CNetplayLink::ConnectCode()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Registered || m_State == State_Connecting ? m_Code : std::string();
}

std::string CNetplayLink::MatchCode()
{
    if (m_Hub != nullptr)
    {
        return m_Hub->MatchCode();
    }
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_UseServer ? m_Code : std::string();
}

std::string CNetplayLink::ServerProblem()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_ServerProblem;
}

std::string CNetplayLink::LocalAddress()
{
    std::vector<std::string> Addresses = NetLocalAddresses();
    return Addresses.empty() ? std::string() : Addresses[0] + ":" + std::to_string(m_Sock->LocalPort());
}

void CNetplayLink::PollServer(double Now)
{
    if (!m_UseServer || !m_Dtls || m_Hub != nullptr)
    {
        return;
    }
    if (m_State == State_Listening)
    {
        double Interval = m_Registered ? NetplayMatch::KeepaliveMs * 1000.0 : 1000000.0;
        if (m_CodeOpen && Now - m_LastServerUs >= Interval)
        {
            if (m_ServerAskedUs == 0)
            {
                m_ServerAskedUs = Now;
            }
            else if (!m_Registered && Now - m_ServerAskedUs > 5000000.0)
            {
                if (m_ServerProblem.empty())
                {
                    NetplayLog("link: no answer from the connect-code server after 5 s");
                }
                m_ServerProblem = "No answer from the connect-code server, so there is no code. Players can still join with your address.";
            }
            m_LastServerUs = Now;
            std::vector<uint8_t> Packet;
            CNetWriter w(Packet);
            w.U8(NetplayMatch::Pkt_Register);
            w.U16(NetplayMatch::Version);
            w.Str(m_Code);
            w.Str(m_Dtls->LocalFingerprint());
            w.Str(m_HideAddress ? std::string() : LocalAddress());
            w.U8(m_HideAddress ? NetplayMatch::Flag_HideAddress : 0);
            SendDatagramTo(m_Server, Packet.data(), Packet.size());
        }
        // Open this side's router to every joiner the server named, for a
        // few seconds
        if (!m_HideAddress && Now - m_LastPunchUs >= 200000)
        {
            m_LastPunchUs = Now;
            for (size_t i = 0; i < m_Introduced.size(); i++)
            {
                if (Now - m_Introduced[i].SinceUs > 10000000.0)
                {
                    continue;
                }
                std::vector<uint8_t> Packet;
                CNetWriter w(Packet);
                w.U8(Pkt_Punch);
                w.U32(0);
                for (size_t a = 0; a < m_Introduced[i].Addresses.size(); a++)
                {
                    SendDatagramTo(m_Introduced[i].Addresses[a], Packet.data(), Packet.size());
                }
            }
        }
    }
    else if (m_State == State_Connecting && m_Candidates.empty() && Now - m_LastServerUs >= 1000000.0)
    {
        m_LastServerUs = Now;
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Lookup);
        w.U16(NetplayMatch::Version);
        w.Str(m_Code);
        w.Str(m_Dtls->LocalFingerprint());
        w.Str(m_HideAddress ? std::string() : LocalAddress());
        w.U8(m_HideAddress ? NetplayMatch::Flag_HideAddress : 0);
        SendDatagramTo(m_Server, Packet.data(), Packet.size());
    }
}

void CNetplayLink::HandleServer(const uint8_t * Data, size_t Size)
{
    CNetReader r(Data, Size);
    uint8_t Type = r.U8();
    r.U16(); // version, checked by the server
    switch (Type)
    {
    case NetplayMatch::Pkt_Registered:
    {
        std::string Code = r.Str();
        if (!r.Bad() && m_State == State_Listening)
        {
            if (Code != m_Code || !m_Registered)
            {
                NetplayLog("link: connect code %s%s", Code.c_str(), m_Code.empty() || Code == m_Code ? "" : " (the old code expired)");
            }
            m_Code = Code;
            m_Registered = true;
            m_ServerProblem.clear();
            m_Arrived.notify_all();
        }
        break;
    }
    case NetplayMatch::Pkt_Found:
    {
        std::string Code = r.Str(), Public = r.Str(), Local = r.Str(), Fingerprint = r.Str();
        uint32_t Token = r.U32();
        if (r.Bad() || m_State != State_Connecting || Code != m_Code || !m_Candidates.empty())
        {
            break;
        }
        NetAddress Address;
        // No address (one of us hides it) or hiding ours: relay only, so
        // the host never sees a packet from our address
        m_RelayOnly = Token != 0 && (m_HideAddress || Public.empty());
        if (m_RelayOnly)
        {
            m_Candidates.push_back(NetplayMatch::HiddenPeerAddress(Token));
        }
        else
        {
            if (NetParseAddress(Public, 0, Address) && Address.Valid())
            {
                m_Candidates.push_back(Address);
            }
            // The host's address on its own network, for two players behind
            // the same router
            if (NetParseAddress(Local, 0, Address) && Address.Valid() && std::find(m_Candidates.begin(), m_Candidates.end(), Address) == m_Candidates.end())
            {
                m_Candidates.push_back(Address);
            }
        }
        if (m_Candidates.empty())
        {
            CloseLocked("The connect-code server sent an address that doesn't work.", false);
            break;
        }
        m_Peer = m_Candidates[0];
        {
            std::string Kinds;
            for (size_t i = 0; i < m_Candidates.size(); i++)
            {
                Kinds += (i == 0 ? "" : ", ") + std::string(NetAddressKind(m_Candidates[i]));
            }
            NetplayLog("link: server found %s; host address: %s%s", Code.c_str(), Kinds.c_str(), Token != 0 ? "; relay available" : "; no relay");
        }
        m_ExpectedFingerprint = Fingerprint;
        m_RelayToken = Token;
        m_FoundUs = NowUs();
        m_LastHelloUs = 0;
        m_LastHeardUs = NowUs(); // a fresh wait for the host itself
        break;
    }
    case NetplayMatch::Pkt_NotFound:
    {
        r.Str();
        std::string Reason = r.Str();
        if (m_State == State_Connecting && m_Candidates.empty())
        {
            NetplayLog("link: server has no lobby with code %s", m_Code.c_str());
            CloseLocked(Reason, false);
        }
        break;
    }
    case NetplayMatch::Pkt_Refused:
    {
        std::string Reason = r.Str();
        if (m_State == State_Connecting && m_Candidates.empty())
        {
            NetplayLog("link: server refused: %s", Reason.c_str());
            CloseLocked(Reason, false);
        }
        else if (m_State == State_Listening)
        {
            if (m_ServerProblem != Reason)
            {
                NetplayLog("link: server refused: %s", Reason.c_str());
            }
            m_ServerProblem = Reason;
        }
        break;
    }
    case NetplayMatch::Pkt_Incoming:
    {
        std::string Public = r.Str(), Local = r.Str(), Fingerprint = r.Str();
        uint32_t Token = r.U32();
        if (r.Bad() || m_State != State_Listening)
        {
            break;
        }
        INTRODUCED Joiner;
        NetAddress Address;
        if (Token != 0 && (m_HideAddress || Public.empty()))
        {
            // Relay only: a stand-in address, never sent to directly
            Joiner.Addresses.push_back(NetplayMatch::HiddenPeerAddress(Token));
        }
        else
        {
            if (NetParseAddress(Public, 0, Address) && Address.Valid())
            {
                Joiner.Addresses.push_back(Address);
            }
            if (NetParseAddress(Local, 0, Address) && Address.Valid() && std::find(Joiner.Addresses.begin(), Joiner.Addresses.end(), Address) == Joiner.Addresses.end())
            {
                Joiner.Addresses.push_back(Address);
            }
        }
        if (Joiner.Addresses.empty())
        {
            break;
        }
        NetplayLog("link: server says a player is joining; their address: %s%s", NetAddressKind(Joiner.Addresses[0]), Token != 0 ? "; relay available" : "");
        Joiner.Fingerprint = Fingerprint;
        Joiner.RelayToken = Token;
        Joiner.SinceUs = NowUs();
        m_Introduced.push_back(Joiner);
        for (size_t i = 0; i < m_Children.size(); i++)
        {
            std::lock_guard<std::recursive_mutex> ChildGuard(m_Children[i]->m_Lock);
            m_Children[i]->m_Introduced.push_back(Joiner);
        }
        m_LastPunchUs = 0; // punch now
        break;
    }
    }
}

bool CNetplayLink::CheckPeerFingerprint()
{
    if (m_ExpectedFingerprint.empty() || m_Dtls->PeerFingerprint() == m_ExpectedFingerprint)
    {
        return true;
    }
    NetplayLog("link: the other player's key doesn't match the one the server named");
    CloseLocked("Security check failed: the other player's key is not the one the connect-code server named. Someone may be in between; try again.", false);
    return false;
}

void CNetplayLink::Close(const std::string & Reason)
{
    std::vector<CNetplayLink *> Children;
    {
        std::lock_guard<std::recursive_mutex> Guard(m_Lock);
        Children = m_Children;
    }
    for (size_t i = 0; i < Children.size(); i++)
    {
        Children[i]->Close(Reason);
    }
    {
        std::lock_guard<std::recursive_mutex> Guard(m_Lock);
        CloseLocked(Reason, true);
    }
    Stop();
}

void CNetplayLink::CloseLocked(const std::string & Reason, bool SayBye)
{
    if (m_State == State_Closed || m_State == State_Idle)
    {
        return;
    }
    if (m_UseServer && m_Registered)
    {
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Unregister);
        w.U16(NetplayMatch::Version);
        w.Str(m_Code);
        SendDatagramTo(m_Server, Packet.data(), Packet.size());
        m_Registered = false;
    }
    if (SayBye && m_State == State_Connected)
    {
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(Pkt_Bye);
        w.U32(m_SessionId);
        w.Str(Reason);
        // Twice, as it is never resent
        SendRaw(Packet);
        SendRaw(Packet);
    }
    static const char * const Names[] = {"idle", "listening", "connecting", "securing", "connected", "closed"};
    if (m_State == State_Connected || m_State == State_Securing)
    {
        // SayBye: this side closed it and Reason is what the other player
        // is told (the host dropping a joiner logs that joiner's message)
        NetplayLog("link: closed while %s%s: %s%s (heard from the other player %.1f s ago, ping %.0f ms)", Names[m_State], m_Relay ? " through the relay" : "", SayBye ? "this side closed it, telling the other player: " : "",
                   Reason.c_str(), (NowUs() - m_LastHeardUs) / 1000000.0, m_RttMs);
    }
    else
    {
        // No other player yet: there is nothing to have heard from
        NetplayLog("link: closed while %s: %s", Names[m_State], Reason.c_str());
    }
    m_State = State_Closed;
    m_CloseReason = Reason;
    if (m_Hub == nullptr)
    {
        m_Socket.Close();
    }
    m_Arrived.notify_all();
}

CNetplayLink::State CNetplayLink::GetState()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_State;
}

std::string CNetplayLink::CloseReason()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_CloseReason;
}

NetAddress CNetplayLink::PeerAddress()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Peer;
}

uint16_t CNetplayLink::LocalPort()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Sock->LocalPort();
}

double CNetplayLink::RttMs()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_RttMs;
}

std::string CNetplayLink::SecurityCode()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Dtls && m_Dtls->Ready() ? m_Dtls->SecurityCode() : std::string();
}

std::string CNetplayLink::LocalFingerprint()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Dtls ? m_Dtls->LocalFingerprint() : std::string();
}

std::string CNetplayLink::PeerFingerprint()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Dtls && m_Dtls->Ready() ? m_Dtls->PeerFingerprint() : std::string();
}

std::string CNetplayLink::CipherSuite()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Dtls && m_Dtls->Ready() ? m_Dtls->CipherSuite() : std::string();
}

double CNetplayLink::SilentMs()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return (NowUs() - m_LastHeardUs) / 1000.0;
}

void CNetplayLink::SetTimeoutMs(double Ms)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_TimeoutMs = Ms;
}

bool CNetplayLink::WaitForMessage(int TimeoutMs)
{
    std::unique_lock<std::recursive_mutex> Guard(m_Lock);
    if (!m_ReliableIn.empty() || !m_UnreliableIn.empty() || !m_MeshIn.empty() || m_State == State_Closed)
    {
        return !m_ReliableIn.empty() || !m_UnreliableIn.empty() || !m_MeshIn.empty();
    }
    m_Arrived.wait_for(Guard, std::chrono::milliseconds(TimeoutMs));
    return !m_ReliableIn.empty() || !m_UnreliableIn.empty() || !m_MeshIn.empty();
}

void CNetplayLink::SetMeshOpen(bool Open)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_MeshOpen = Open;
    if (!Open)
    {
        m_MeshIn.clear();
    }
}

void CNetplayLink::SendMesh(const NetAddress & To, const std::vector<uint8_t> & Packet)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (!m_MeshOpen || m_State != State_Connected || m_Relay || !To.Valid())
    {
        return;
    }
    SendDatagramTo(To, Packet.data(), Packet.size());
}

bool CNetplayLink::PopMesh(std::vector<uint8_t> & Packet)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (m_MeshIn.empty())
    {
        return false;
    }
    Packet.swap(m_MeshIn.front());
    m_MeshIn.pop_front();
    return true;
}

void CNetplayLink::SendDatagram(const uint8_t * Data, size_t Size)
{
    if (Muted())
    {
        return;
    }
    if (m_Relay)
    {
        SendViaRelay(Data, Size);
        return;
    }
    m_Sock->SendTo(m_Peer, Data, Size);
}

void CNetplayLink::ReplyTo(const NetAddress & From, const std::vector<uint8_t> & Packet)
{
    if (Muted())
    {
        return;
    }
    // A packet that came through the relay is answered the same way
    if (m_InRelay)
    {
        SendViaRelay(Packet.data(), Packet.size());
    }
    else
    {
        m_Sock->SendTo(From, Packet.data(), Packet.size());
    }
}

void CNetplayLink::SendViaRelay(const uint8_t * Data, size_t Size)
{
    std::vector<uint8_t> Packet;
    Packet.reserve(Size + 7);
    CNetWriter w(Packet);
    w.U8(NetplayMatch::Pkt_Relay);
    w.U16(NetplayMatch::Version);
    w.U32(m_RelayToken);
    w.Bytes(Data, Size);
    m_Sock->SendTo(m_Server, Packet.data(), Packet.size());
}

bool CNetplayLink::ServerAddress(NetAddress & Out)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (!m_UseServer)
    {
        return false;
    }
    Out = m_Server;
    return true;
}

bool CNetplayLink::Relayed()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_Relay;
}

void CNetplayLink::SendDatagramTo(const NetAddress & To, const uint8_t * Data, size_t Size)
{
    if (Muted())
    {
        return;
    }
    m_Sock->SendTo(To, Data, Size);
}

void CNetplayLink::SendRaw(const std::vector<uint8_t> & Packet)
{
    // Only hello and welcome go out in the clear (SendControl); everything
    // else waits for the secure connection
    if (m_Dtls && m_Dtls->Ready())
    {
        m_Dtls->Send(Packet.data(), Packet.size());
    }
}

void CNetplayLink::SendControl(uint8_t Type, uint32_t Value)
{
    std::vector<uint8_t> Packet;
    CNetWriter w(Packet);
    w.U8(Type);
    w.U32(m_SessionId);
    if (Type == Pkt_Hello || Type == Pkt_Welcome)
    {
        w.U16(ProtocolVersion);
    }
    else if (Type == Pkt_Ack)
    {
        w.U32(Value);
    }
    else if (Type == Pkt_Ping)
    {
        w.U64((uint64_t)NowUs());
    }
    if (Type == Pkt_Hello || Type == Pkt_Welcome)
    {
        SendDatagram(Packet.data(), Packet.size());
    }
    else
    {
        SendRaw(Packet);
    }
}

void CNetplayLink::SendReliable(const std::vector<uint8_t> & Message)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    m_SendQueue.push_back(Message);
    if (m_State == State_Connected)
    {
        FillWindow(NowUs());
    }
}

void CNetplayLink::FillWindow(double Now)
{
    while (!m_SendQueue.empty() && m_InFlight.size() < MaxInFlight)
    {
        uint32_t Seq = m_NextSendSeq++;
        OUTGOING & Out = m_InFlight[Seq];
        CNetWriter w(Out.Packet);
        w.U8(Pkt_Reliable);
        w.U32(m_SessionId);
        w.U32(Seq);
        w.Bytes(m_SendQueue.front().data(), m_SendQueue.front().size());
        m_SendQueue.pop_front();
        Out.LastSentUs = Now;
        Out.Sends = 1;
        SendRaw(Out.Packet);
    }
}

bool CNetplayLink::PopReliable(std::vector<uint8_t> & Message)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (m_ReliableIn.empty())
    {
        return false;
    }
    Message.swap(m_ReliableIn.front());
    m_ReliableIn.pop_front();
    return true;
}

size_t CNetplayLink::ReliablePending()
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    return m_SendQueue.size() + m_InFlight.size();
}

void CNetplayLink::SendUnreliable(const std::vector<uint8_t> & Message)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (m_State != State_Connected)
    {
        return;
    }
    std::vector<uint8_t> Packet;
    Packet.reserve(Message.size() + 5);
    CNetWriter w(Packet);
    w.U8(Pkt_Unreliable);
    w.U32(m_SessionId);
    w.Bytes(Message.data(), Message.size());
    SendRaw(Packet);
}

bool CNetplayLink::PopUnreliable(std::vector<uint8_t> & Message)
{
    std::lock_guard<std::recursive_mutex> Guard(m_Lock);
    if (m_UnreliableIn.empty())
    {
        return false;
    }
    Message.swap(m_UnreliableIn.front());
    m_UnreliableIn.pop_front();
    return true;
}

void CNetplayLink::Connected(const NetAddress & Peer)
{
    if (m_UseServer && m_Registered)
    {
        // The lobby is full: the code stops working
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Unregister);
        w.U16(NetplayMatch::Version);
        w.Str(m_Code);
        SendDatagramTo(m_Server, Packet.data(), Packet.size());
        m_Registered = false;
    }
    m_Peer = Peer;
    m_State = State_Connected;
    m_LastHeardUs = NowUs();
    m_LastPingUs = 0;
    m_LastHealthUs = NowUs();
    m_LongestSilenceUs = 0;
    m_Resends = 0;
    NetplayLog("link: connected (%s, other player's address: %s, %s, secure handshake %.1f s)", m_Relay ? "through the relay" : "direct", NetAddressKind(Peer),
               m_Dtls ? m_Dtls->CipherSuite().c_str() : "not encrypted", (NowUs() - m_SecuringSinceUs) / 1000000.0);
    FillWindow(NowUs());
    m_Arrived.notify_all();
}

void CNetplayLink::StartSecuring(const NetAddress & Peer, CNetplayDtls::Role Role)
{
    m_Peer = Peer;
    m_State = State_Securing;
    m_SecuringSinceUs = NowUs();
    NetplayLog("link: other player answered (%s, address: %s); setting up the secure connection", m_Relay ? "through the relay" : "direct", NetAddressKind(Peer));
    m_LastHeardUs = m_SecuringSinceUs;
    if (!m_Dtls)
    {
        m_Dtls.reset(new CNetplayDtls);
    }
    std::string Error;
    CNetplayDtls::SENDER Send = [this](const uint8_t * Data, size_t Size) { SendDatagram(Data, Size); };
    if (!m_Dtls->Start(Role, Send, Error))
    {
        CloseLocked("Could not start a secure connection: " + Error, false);
    }
}

void CNetplayLink::PollLocked(double Now)
{
    uint8_t Buffer[2048];
    NetAddress From;
    int Got;
    const bool Simulating = m_SimLagMs > 0 || m_SimJitterMs > 0 || m_SimLossPercent > 0 || m_SpikeEveryUs > 0;
    // Where this moment falls in the spike cycle (the first spike comes one
    // period in, after the game has started)
    double HoldUntil = 0;
    bool Dropping = false;
    if (m_SpikeEveryUs > 0 && Now - m_SimStartUs >= m_SpikeEveryUs)
    {
        double Phase = fmod(Now - m_SimStartUs, m_SpikeEveryUs);
        if (Phase < m_SpikeHoldUs)
        {
            HoldUntil = Now - Phase + m_SpikeHoldUs;
        }
        else if (Phase < m_SpikeHoldUs + m_SpikeDropUs)
        {
            Dropping = true;
        }
    }
    while (m_State != State_Closed && m_Hub == nullptr && (Got = m_Socket.RecvFrom(From, Buffer, sizeof(Buffer))) >= 0)
    {
        if (m_SimMute)
        {
            continue;
        }
        if (!Simulating)
        {
            HandlePacket(From, Buffer, (size_t)Got);
            continue;
        }
        m_SimRandom = m_SimRandom * 1103515245 + 12345;
        double Roll = ((m_SimRandom >> 8) & 0xFFFF) / 65536.0;
        if (Roll * 100.0 < m_SimLossPercent || Dropping)
        {
            continue;
        }
        m_SimRandom = m_SimRandom * 1103515245 + 12345;
        double Jitter = ((m_SimRandom >> 8) & 0xFFFF) / 65536.0 * m_SimJitterMs;
        double Arrive = Now + (m_SimLagMs + Jitter) * 1000.0;
        if (Arrive < HoldUntil)
        {
            Arrive = HoldUntil;
        }
        m_SimHeld.insert(std::make_pair(Arrive, std::make_pair(From, std::vector<uint8_t>(Buffer, Buffer + Got))));
    }
    while (m_State != State_Closed && !m_SimHeld.empty() && m_SimHeld.begin()->first <= Now)
    {
        std::pair<NetAddress, std::vector<uint8_t>> Packet = m_SimHeld.begin()->second;
        m_SimHeld.erase(m_SimHeld.begin());
        HandlePacket(Packet.first, Packet.second.data(), Packet.second.size());
    }
    PollServer(Now);
    if (m_State == State_Connecting && !m_Candidates.empty() && Now - m_LastHelloUs >= HelloIntervalUs)
    {
        m_LastHelloUs = Now;
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(Pkt_Hello);
        w.U32(m_SessionId);
        w.U16(ProtocolVersion);
        if (!m_ForceRelay && !m_RelayOnly)
        {
            for (size_t i = 0; i < m_Candidates.size(); i++)
            {
                SendDatagramTo(m_Candidates[i], Packet.data(), Packet.size());
            }
        }
        // Nothing back directly for a while: try through the server too
        if (m_UseServer && m_RelayToken != 0 && (m_ForceRelay || m_RelayOnly || Now - m_FoundUs >= NetplayMatch::RelayAfterMs * 1000.0))
        {
            if (!m_TriedRelay)
            {
                m_TriedRelay = true;
                NetplayLog("link: %s", m_ForceRelay || m_RelayOnly ? "saying hello through the relay only" : "no direct answer yet; also trying through the relay");
            }
            SendViaRelay(Packet.data(), Packet.size());
        }
    }
    if (m_State == State_Connected)
    {
        if (Now - m_LastPingUs >= PingIntervalUs)
        {
            m_LastPingUs = Now;
            SendControl(Pkt_Ping);
        }
        // Link health, once a minute
        if (Now - m_LastHealthUs >= 60000000.0)
        {
            NetplayLog("link: ping %.0f ms, longest silence %.0f ms, resent %u messages in the last minute", m_RttMs, m_LongestSilenceUs / 1000.0, m_Resends);
            m_LastHealthUs = Now;
            m_LongestSilenceUs = 0;
            m_Resends = 0;
        }
        double ResendUs = m_RttMs * 1500.0;
        ResendUs = ResendUs < MinResendUs ? MinResendUs : ResendUs;
        for (std::map<uint32_t, OUTGOING>::iterator i = m_InFlight.begin(); i != m_InFlight.end(); ++i)
        {
            if (Now - i->second.LastSentUs >= ResendUs)
            {
                i->second.LastSentUs = Now;
                i->second.Sends += 1;
                m_Resends += 1;
                SendRaw(i->second.Packet);
            }
        }
    }
    if (m_State == State_Securing && m_Dtls)
    {
        m_Dtls->Poll(); // handshake retransmissions
        if (m_Dtls->Failed())
        {
            CloseLocked("Could not set up a secure connection: " + m_Dtls->Error(), false);
        }
        else if ((Now - m_SecuringSinceUs) / 1000.0 > m_TimeoutMs)
        {
            CloseLocked("Could not set up a secure connection with the other player (no answer).", false);
        }
    }
    if ((m_State == State_Connected || m_State == State_Connecting) && (Now - m_LastHeardUs) / 1000.0 > m_TimeoutMs)
    {
        CloseLocked(m_State == State_Connecting ? (m_Candidates.empty() ? std::string("No answer from the connect-code server. Check your internet, or join with the host's address.") : (m_UseServer ? std::string(m_RelayToken != 0 ? "Could not reach the host, directly or through the connect-code server. Check that the host is still in the lobby, then join again with a new code." : "Could not reach the host. One of your routers may block direct connections; try joining with the host's address.") : "No answer from the host. Check the address, that the host is in the lobby (or the match is still running), and that UDP port " + std::to_string(m_Peer.Port) + " is forwarded to the host's PC.")) : std::string("Connection lost: nothing heard from the other player for a while."), false);
    }
}

void CNetplayLink::HandlePacket(const NetAddress & From, const uint8_t * Data, size_t Size)
{
    if (!m_Children.empty() && !m_InRelay && DispatchToChild(From, Data, Size))
    {
        return;
    }
    if (Size > 0 && Data[0] == CNetplayDtls::MeshPacketType)
    {
        // Another joiner's inputs, straight from them (opened by the session)
        if (m_MeshOpen && !m_InRelay && m_State == State_Connected && m_MeshIn.size() < 256)
        {
            m_MeshIn.push_back(std::vector<uint8_t>(Data, Data + Size));
            m_Arrived.notify_all();
        }
        return;
    }
    if (CNetplayDtls::IsDtlsRecord(Data, Size))
    {
        if (!m_Dtls || From != m_Peer || (m_State != State_Securing && m_State != State_Connected))
        {
            return;
        }
        std::vector<std::vector<uint8_t>> Plain;
        m_Dtls->Feed(Data, Size, Plain);
        if (m_Dtls->Failed())
        {
            CloseLocked(m_State == State_Securing ? "Could not set up a secure connection: " + m_Dtls->Error() : "The secure connection broke: " + m_Dtls->Error(), false);
            return;
        }
        if (m_State == State_Securing && m_Dtls->Ready())
        {
            if (!CheckPeerFingerprint())
            {
                return;
            }
            Connected(m_Peer);
        }
        for (size_t i = 0; i < Plain.size() && m_State == State_Connected; i++)
        {
            HandleDecrypted(Plain[i].data(), Plain[i].size());
        }
        return;
    }

    if (NetplayMatch::IsMatchPacket(Data, Size))
    {
        if (!m_UseServer || From != m_Server || m_InRelay)
        {
            return;
        }
        if (Data[0] != NetplayMatch::Pkt_Relay)
        {
            HandleServer(Data, Size);
            return;
        }
        // A link packet from the other player, through the server
        CNetReader r(Data, Size);
        r.U8();
        r.U16();
        uint32_t Token = r.U32();
        if (r.Bad() || Token == 0)
        {
            return;
        }
        NetAddress Sender;
        if (m_State == State_Listening)
        {
            for (size_t i = 0; i < m_Introduced.size(); i++)
            {
                if (m_Introduced[i].RelayToken == Token)
                {
                    Sender = m_Introduced[i].Addresses[0];
                    m_RelayToken = Token;
                }
            }
        }
        else if (Token == m_RelayToken)
        {
            Sender = m_Peer;
        }
        if (!Sender.Valid())
        {
            return;
        }
        m_InRelay = true;
        HandlePacket(Sender, Data + 7, Size - 7);
        m_InRelay = false;
        return;
    }

    CNetReader r(Data, Size);
    uint8_t Type = r.U8();
    uint32_t SessionId = r.U32();
    if (r.Bad() || Type == Pkt_Punch)
    {
        return;
    }

    if (Type == Pkt_Hello)
    {
        uint16_t Version = r.U16();
        if (m_State == State_Listening)
        {
            if (m_HideAddress && m_UseServer && !m_InRelay)
            {
                return; // hiding: joiners come through the relay only
            }
            if (Version != ProtocolVersion)
            {
                std::vector<uint8_t> Packet;
                CNetWriter w(Packet);
                w.U8(Pkt_Busy);
                w.U32(SessionId);
                w.Str("The host runs a different netplay version.");
                ReplyTo(From, Packet);
                return;
            }
            m_SessionId = SessionId;
            // A joiner the connect-code server named must show the key the
            // server was given
            m_ExpectedFingerprint.clear();
            for (size_t i = 0; i < m_Introduced.size(); i++)
            {
                if (std::find(m_Introduced[i].Addresses.begin(), m_Introduced[i].Addresses.end(), From) != m_Introduced[i].Addresses.end())
                {
                    m_ExpectedFingerprint = m_Introduced[i].Fingerprint;
                }
            }
            m_Relay = m_InRelay;
            StartSecuring(From, CNetplayDtls::Role_Server);
            SendControl(Pkt_Welcome);
        }
        else if ((m_State == State_Securing || m_State == State_Connected) && From == m_Peer && SessionId == m_SessionId)
        {
            SendControl(Pkt_Welcome); // our welcome was lost
        }
        else if (SessionId == m_SessionId && m_State != State_Listening)
        {
            // The same joiner trying our other address (public and local);
            // the first one to arrive is used
        }
        else
        {
            std::vector<uint8_t> Packet;
            CNetWriter w(Packet);
            w.U8(Pkt_Busy);
            w.U32(SessionId);
            w.Str("This lobby is full.");
            ReplyTo(From, Packet);
        }
        return;
    }

    bool FromHost = From == m_Peer || (m_State == State_Connecting && std::find(m_Candidates.begin(), m_Candidates.end(), From) != m_Candidates.end());
    if (!FromHost || SessionId != m_SessionId)
    {
        return; // not from our peer
    }

    // Only the welcome and busy answers come in the clear; anything else
    // unencrypted is ignored
    if (Type == Pkt_Welcome && m_State == State_Connecting)
    {
        m_LastHeardUs = NowUs();
        if (r.U16() != ProtocolVersion)
        {
            CloseLocked("The host runs a different netplay version.", false);
            return;
        }
        m_Relay = m_InRelay;
        StartSecuring(From, CNetplayDtls::Role_Client);
    }
    else if (Type == Pkt_Busy && m_State == State_Connecting)
    {
        CloseLocked(r.Str(), false);
    }
}

void CNetplayLink::HandleDecrypted(const uint8_t * Data, size_t Size)
{
    CNetReader r(Data, Size);
    uint8_t Type = r.U8();
    uint32_t SessionId = r.U32();
    if (r.Bad() || SessionId != m_SessionId)
    {
        return;
    }
    double Heard = NowUs();
    if (m_State == State_Connected && Heard - m_LastHeardUs > m_LongestSilenceUs)
    {
        m_LongestSilenceUs = Heard - m_LastHeardUs;
    }
    m_LastHeardUs = Heard;

    switch (Type)
    {
    case Pkt_Reliable:
        if (m_State == State_Connected)
        {
            uint32_t Seq = r.U32();
            if (r.Bad())
            {
                return;
            }
            SendControl(Pkt_Ack, Seq);
            if (Seq < m_NextRecvSeq)
            {
                return; // already delivered, our ack was lost
            }
            std::vector<uint8_t> Message(Data + (Size - r.Remaining()), Data + Size);
            if (Seq == m_NextRecvSeq)
            {
                m_ReliableIn.push_back(Message);
                m_NextRecvSeq += 1;
                std::map<uint32_t, std::vector<uint8_t>>::iterator Next;
                while ((Next = m_OutOfOrder.find(m_NextRecvSeq)) != m_OutOfOrder.end())
                {
                    m_ReliableIn.push_back(Next->second);
                    m_OutOfOrder.erase(Next);
                    m_NextRecvSeq += 1;
                }
                m_Arrived.notify_all();
            }
            else if (Seq - m_NextRecvSeq < 4096)
            {
                m_OutOfOrder[Seq] = Message;
            }
        }
        break;
    case Pkt_Ack:
    {
        uint32_t Seq = r.U32();
        std::map<uint32_t, OUTGOING>::iterator Found = m_InFlight.find(Seq);
        if (!r.Bad() && Found != m_InFlight.end())
        {
            m_InFlight.erase(Found);
            FillWindow(NowUs());
        }
        break;
    }
    case Pkt_Unreliable:
        if (m_State == State_Connected)
        {
            if (m_UnreliableIn.size() >= MaxQueuedIn)
            {
                m_UnreliableIn.pop_front();
            }
            m_UnreliableIn.push_back(std::vector<uint8_t>(Data + (Size - r.Remaining()), Data + Size));
            m_Arrived.notify_all();
        }
        break;
    case Pkt_Ping:
    {
        uint64_t Sent = r.U64();
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(Pkt_Pong);
        w.U32(m_SessionId);
        w.U64(Sent);
        SendRaw(Packet);
        break;
    }
    case Pkt_Pong:
    {
        uint64_t Sent = r.U64();
        if (!r.Bad())
        {
            double Sample = (NowUs() - (double)Sent) / 1000.0;
            if (Sample >= 0 && Sample < 10000)
            {
                m_RttMs = m_RttMs == 0 ? Sample : m_RttMs * 0.8 + Sample * 0.2;
            }
        }
        break;
    }
    case Pkt_Bye:
    {
        std::string Reason = r.Str();
        // (a plain goodbye has nothing more to say)
        CloseLocked(Reason.empty() || Reason == "left" || Reason == "left the game" ? std::string("The other player left.") : "The other player left: " + Reason, false);
        break;
    }
    }
}
