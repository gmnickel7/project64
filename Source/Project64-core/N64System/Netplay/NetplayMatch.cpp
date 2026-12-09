#include "NetplayMatch.h"
#include "NetplayWire.h"
#include <chrono>

using namespace NetplayMatch;

CMatchServer::CMatchServer() :
    m_Random(std::random_device()()),
    m_LastSweepUs(0)
{
}

bool CMatchServer::Open(uint16_t Port)
{
    return m_Socket.Open(Port);
}

uint16_t CMatchServer::LocalPort() const
{
    return m_Socket.LocalPort();
}

const std::string & CMatchServer::LastError() const
{
    return m_Socket.LastError();
}

size_t CMatchServer::HostCount() const
{
    return m_Hosts.size();
}

size_t CMatchServer::RelayCount() const
{
    return m_Relays.size();
}

std::vector<std::string> CMatchServer::TakeLog()
{
    std::vector<std::string> Log;
    Log.swap(m_Log);
    return Log;
}

void CMatchServer::Send(const NetAddress & To, const std::vector<uint8_t> & Packet)
{
    m_Socket.SendTo(To, Packet.data(), Packet.size());
}

void CMatchServer::Refuse(const NetAddress & To, const std::string & Reason)
{
    std::vector<uint8_t> Packet;
    CNetWriter w(Packet);
    w.U8(Pkt_Refused);
    w.U16(Version);
    w.Str(Reason);
    Send(To, Packet);
}

static bool IsCodeShape(const std::string & Code)
{
    if (Code.size() != 9 || Code[4] != '-')
    {
        return false;
    }
    for (int i = 0; i < 4; i++)
    {
        if (Code[i] < 'A' || Code[i] > 'Z' || Code[5 + i] < '0' || Code[5 + i] > '9')
        {
            return false;
        }
    }
    return true;
}

std::string CMatchServer::NewCode()
{
    // No I or O, which look like 1 and 0
    static const char Letters[] = "ABCDEFGHJKLMNPQRSTUVWXYZ";
    for (;;)
    {
        std::string Code;
        for (int i = 0; i < 4; i++)
        {
            Code += Letters[m_Random() % (sizeof(Letters) - 1)];
        }
        Code += '-';
        for (int i = 0; i < 4; i++)
        {
            Code += (char)('0' + m_Random() % 10);
        }
        if (m_Hosts.find(Code) == m_Hosts.end())
        {
            return Code;
        }
    }
}

void CMatchServer::Poll(int WaitMs)
{
    m_Socket.Wait(WaitMs);
    uint8_t Buffer[1500];
    NetAddress From;
    int Got;
    double Now = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
    while ((Got = m_Socket.RecvFrom(From, Buffer, sizeof(Buffer))) >= 0)
    {
        Handle(From, Buffer, (size_t)Got, Now);
    }
    if (Now - m_LastSweepUs >= 1000000)
    {
        m_LastSweepUs = Now;
        for (std::map<std::string, HOST>::iterator i = m_Hosts.begin(); i != m_Hosts.end();)
        {
            if (Now - i->second.LastUs > ForgetHostMs * 1000.0)
            {
                m_Log.push_back("forgot " + i->first + " (no keepalive)");
                i = m_Hosts.erase(i);
            }
            else
            {
                ++i;
            }
        }
        for (std::map<uint32_t, RELAY>::iterator i = m_Relays.begin(); i != m_Relays.end();)
        {
            i = Now - i->second.LastUs > RelayIdleMs * 1000.0 ? m_Relays.erase(i) : ++i;
        }
        for (std::map<uint32_t, GUESSES>::iterator i = m_Guesses.begin(); i != m_Guesses.end();)
        {
            i = Now - i->second.WindowStartUs > 60000000.0 ? m_Guesses.erase(i) : ++i;
        }
    }
}

void CMatchServer::Handle(const NetAddress & From, const uint8_t * Data, size_t Size, double Now)
{
    if (!IsMatchPacket(Data, Size))
    {
        return;
    }
    CNetReader r(Data, Size);
    uint8_t Type = r.U8();
    uint16_t PeerVersion = r.U16();
    if (PeerVersion != Version)
    {
        Refuse(From, "This game version doesn't match the connect-code server. Update the game.");
        return;
    }

    if (Type == Pkt_Relay)
    {
        uint32_t Token = r.U32();
        std::map<uint32_t, RELAY>::iterator Pair = m_Relays.find(Token);
        if (r.Bad() || Pair == m_Relays.end())
        {
            return;
        }
        RELAY & Relay = Pair->second;
        if (From != Relay.Host && From != Relay.Joiner)
        {
            return;
        }
        Relay.LastUs = Now;
        // Passed on unchanged: the player's DTLS records stay end-to-end
        m_Socket.SendTo(From == Relay.Host ? Relay.Joiner : Relay.Host, Data, Size);
        return;
    }

    if (Type == Pkt_Register)
    {
        std::string Code = r.Str();
        std::string Fingerprint = r.Str();
        std::string Local = r.Str();
        uint8_t Flags = r.Remaining() > 0 ? r.U8() : 0;
        if (r.Bad() || Fingerprint.size() != 64)
        {
            return;
        }
        // A keepalive keeps its code when the key matches (the address may
        // change if the host's router picks a new port). A code the server
        // doesn't know (it restarted) is taken back if it is free.
        std::map<std::string, HOST>::iterator Found = m_Hosts.find(Code);
        bool IsNew = Found == m_Hosts.end();
        if (!IsCodeShape(Code) || (!IsNew && Found->second.Fingerprint != Fingerprint))
        {
            Code = NewCode();
            IsNew = true;
        }
        if (IsNew)
        {
            m_Log.push_back("registered " + Code);
        }
        HOST & Host = m_Hosts[Code];
        Host.Public = From;
        Host.Local = Local;
        Host.Fingerprint = Fingerprint;
        Host.Hide = (Flags & Flag_HideAddress) != 0;
        Host.LastUs = Now;

        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(Pkt_Registered);
        w.U16(Version);
        w.Str(Code);
        Send(From, Packet);
        return;
    }

    if (Type == Pkt_Unregister)
    {
        std::string Code = r.Str();
        std::map<std::string, HOST>::iterator Found = m_Hosts.find(Code);
        if (!r.Bad() && Found != m_Hosts.end() && Found->second.Public == From)
        {
            m_Hosts.erase(Found);
            m_Log.push_back("closed " + Code);
        }
        return;
    }

    if (Type == Pkt_Lookup)
    {
        std::string Code = r.Str();
        std::string Fingerprint = r.Str();
        std::string Local = r.Str();
        uint8_t Flags = r.Remaining() > 0 ? r.U8() : 0;
        if (r.Bad() || Fingerprint.size() != 64)
        {
            return;
        }
        GUESSES & Guesses = m_Guesses[From.Ip];
        if (Guesses.Count == 0 || Now - Guesses.WindowStartUs > 60000000.0)
        {
            Guesses.WindowStartUs = Now;
            Guesses.Count = 0;
        }
        if (++Guesses.Count > LookupsPerMinute)
        {
            Refuse(From, "Too many tries. Wait a minute, then join again.");
            return;
        }
        std::map<std::string, HOST>::iterator Found = m_Hosts.find(Code);
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        if (Found == m_Hosts.end())
        {
            w.U8(Pkt_NotFound);
            w.U16(Version);
            w.Str(Code);
            w.Str("No lobby has that code. Check it with the host; codes stop working when the host leaves.");
            Send(From, Packet);
            return;
        }
        const HOST & Host = Found->second;
        // A relay between the two, for routers that block direct packets
        if (m_Relays.size() >= MaxRelays)
        {
            Refuse(From, "The connect-code server is full right now. Try again in a minute.");
            return;
        }
        uint32_t Token;
        do
        {
            Token = (uint32_t)m_Random();
        } while (Token == 0 || m_Relays.find(Token) != m_Relays.end());
        RELAY & Relay = m_Relays[Token];
        Relay.Host = Host.Public;
        Relay.Joiner = From;
        Relay.LastUs = Now;

        // "Hide my IP" on either side: no addresses, relay only
        bool Hide = Host.Hide || (Flags & Flag_HideAddress) != 0;
        w.U8(Pkt_Found);
        w.U16(Version);
        w.Str(Code);
        w.Str(Hide ? std::string() : Host.Public.ToString());
        w.Str(Hide ? std::string() : Host.Local);
        w.Str(Host.Fingerprint);
        w.U32(Token);
        Send(From, Packet);

        std::vector<uint8_t> ToHost;
        CNetWriter h(ToHost);
        h.U8(Pkt_Incoming);
        h.U16(Version);
        h.Str(Hide ? std::string() : From.ToString());
        h.Str(Hide ? std::string() : Local);
        h.Str(Fingerprint);
        h.U32(Token);
        Send(Host.Public, ToHost);
        m_Log.push_back("introduced a player to " + Code + (Hide ? " (addresses hidden)" : ""));
    }
}
