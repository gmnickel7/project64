#include "stdafx.h"

#include "NetplayLink.h"
#include "NetplayWire.h"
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
    m_State(State_Idle),
    m_SessionId(0),
    m_SecuringSinceUs(0),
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
    m_SimStartUs(NowUs())
{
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
        m_Socket.Wait(2);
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
    m_State = State_Listening;
    m_LastHeardUs = NowUs();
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
    srand((unsigned)time(nullptr) ^ (unsigned)(NowUs()));
    m_SessionId = ((uint32_t)rand() << 16) ^ (uint32_t)rand() ^ (uint32_t)NowUs();
    if (m_SessionId == 0)
    {
        m_SessionId = 1;
    }
    m_State = State_Connecting;
    m_LastHeardUs = NowUs();
    m_LastHelloUs = 0;
    Start();
    return true;
}

void CNetplayLink::Close(const std::string & Reason)
{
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
    m_State = State_Closed;
    m_CloseReason = Reason;
    m_Socket.Close();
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
    return m_Socket.LocalPort();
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
    if (!m_ReliableIn.empty() || !m_UnreliableIn.empty() || m_State == State_Closed)
    {
        return !m_ReliableIn.empty() || !m_UnreliableIn.empty();
    }
    m_Arrived.wait_for(Guard, std::chrono::milliseconds(TimeoutMs));
    return !m_ReliableIn.empty() || !m_UnreliableIn.empty();
}

void CNetplayLink::SendDatagram(const uint8_t * Data, size_t Size)
{
    m_Socket.SendTo(m_Peer, Data, Size);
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
    m_Peer = Peer;
    m_State = State_Connected;
    m_LastHeardUs = NowUs();
    m_LastPingUs = 0;
    FillWindow(NowUs());
    m_Arrived.notify_all();
}

void CNetplayLink::StartSecuring(const NetAddress & Peer, CNetplayDtls::Role Role)
{
    m_Peer = Peer;
    m_State = State_Securing;
    m_SecuringSinceUs = NowUs();
    m_LastHeardUs = m_SecuringSinceUs;
    m_Dtls.reset(new CNetplayDtls);
    std::string Error;
    if (!m_Dtls->Start(Role, [this](const uint8_t * Data, size_t Size) { SendDatagram(Data, Size); }, Error))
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
    while (m_State != State_Closed && (Got = m_Socket.RecvFrom(From, Buffer, sizeof(Buffer))) >= 0)
    {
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
    if (m_State == State_Connecting && Now - m_LastHelloUs >= HelloIntervalUs)
    {
        m_LastHelloUs = Now;
        SendControl(Pkt_Hello);
    }
    if (m_State == State_Connected)
    {
        if (Now - m_LastPingUs >= PingIntervalUs)
        {
            m_LastPingUs = Now;
            SendControl(Pkt_Ping);
        }
        double ResendUs = m_RttMs * 1500.0;
        ResendUs = ResendUs < MinResendUs ? MinResendUs : ResendUs;
        for (std::map<uint32_t, OUTGOING>::iterator i = m_InFlight.begin(); i != m_InFlight.end(); ++i)
        {
            if (Now - i->second.LastSentUs >= ResendUs)
            {
                i->second.LastSentUs = Now;
                i->second.Sends += 1;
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
        CloseLocked(m_State == State_Connecting ? "No answer from the host. Check the address and that the host is in the lobby." : "Connection lost: nothing heard from the other player for a while.", false);
    }
}

void CNetplayLink::HandlePacket(const NetAddress & From, const uint8_t * Data, size_t Size)
{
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
            Connected(m_Peer);
        }
        for (size_t i = 0; i < Plain.size() && m_State == State_Connected; i++)
        {
            HandleDecrypted(Plain[i].data(), Plain[i].size());
        }
        return;
    }

    CNetReader r(Data, Size);
    uint8_t Type = r.U8();
    uint32_t SessionId = r.U32();
    if (r.Bad())
    {
        return;
    }

    if (Type == Pkt_Hello)
    {
        uint16_t Version = r.U16();
        if (m_State == State_Listening)
        {
            if (Version != ProtocolVersion)
            {
                std::vector<uint8_t> Packet;
                CNetWriter w(Packet);
                w.U8(Pkt_Busy);
                w.U32(SessionId);
                w.Str("The host runs a different netplay version.");
                m_Socket.SendTo(From, Packet.data(), Packet.size());
                return;
            }
            m_SessionId = SessionId;
            StartSecuring(From, CNetplayDtls::Role_Server);
            SendControl(Pkt_Welcome);
        }
        else if ((m_State == State_Securing || m_State == State_Connected) && From == m_Peer && SessionId == m_SessionId)
        {
            SendControl(Pkt_Welcome); // our welcome was lost
        }
        else
        {
            std::vector<uint8_t> Packet;
            CNetWriter w(Packet);
            w.U8(Pkt_Busy);
            w.U32(SessionId);
            w.Str("This lobby is full.");
            m_Socket.SendTo(From, Packet.data(), Packet.size());
        }
        return;
    }

    if (From != m_Peer || SessionId != m_SessionId)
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
    m_LastHeardUs = NowUs();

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
        CloseLocked(Reason.empty() ? std::string("The other player left.") : "The other player left: " + Reason, false);
        break;
    }
    }
}
