#include "NetplayMatch.h"
#include "NetplayWire.h"
#include <algorithm>
#include <chrono>
#include <ctype.h>
#include <stdio.h>

using namespace NetplayMatch;

CMatchServer::CMatchServer() :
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

void CMatchServer::Log(const std::string & Code, const std::string & Text)
{
    time_t Now = time(nullptr);
    struct tm Utc;
#ifdef _WIN32
    gmtime_s(&Utc, &Now);
#else
    gmtime_r(&Now, &Utc);
#endif
    char Stamp[32];
    strftime(Stamp, sizeof(Stamp), "%Y-%m-%d %H:%M:%S", &Utc);
    std::string Line = std::string(Stamp) + " UTC  " + Text;
    m_Log.push_back(Line);
    if (Code.empty())
    {
        return;
    }
    HISTORY Entry;
    Entry.Code = Code;
    Entry.Line = Line;
    Entry.When = Now;
    m_History.push_back(Entry);
    while (m_History.size() > 5000 || (!m_History.empty() && Now - m_History.front().When > 24 * 3600))
    {
        m_History.pop_front();
    }
}

void CMatchServer::EndRelay(const RELAY & Relay, const char * Why, double Now)
{
    if (Relay.FirstUsedUs == 0)
    {
        return; // never used: the two connected directly
    }
    char Text[256];
    snprintf(Text, sizeof(Text), "relay for %s ended (%s) after %.0f s: %llu packets to the joiner, %llu to the host, %.1f MB", Relay.Code.c_str(), Why,
             (Now - Relay.FirstUsedUs) / 1000000.0, (unsigned long long)Relay.ToJoiner, (unsigned long long)Relay.ToHost, Relay.Bytes / 1048576.0);
    Log(Relay.Code, Text);
}

void CMatchServer::SendLog(const NetAddress & To, const std::string & Code)
{
    // The newest lines about this code, split into packets that fit a datagram
    std::vector<std::string> Lines;
    for (std::deque<HISTORY>::const_iterator i = m_History.begin(); i != m_History.end(); ++i)
    {
        if (i->Code == Code)
        {
            Lines.push_back(i->Line);
        }
    }
    if (Lines.size() > 60)
    {
        Lines.erase(Lines.begin(), Lines.end() - 60);
    }
    std::vector<std::string> Parts(1);
    for (size_t i = 0; i < Lines.size(); i++)
    {
        if (!Parts.back().empty() && Parts.back().size() + Lines[i].size() + 1 > 1000)
        {
            Parts.push_back(std::string());
        }
        Parts.back() += Lines[i].substr(0, 1000) + "\n";
    }
    for (size_t i = 0; i < Parts.size() && i < 255; i++)
    {
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(Pkt_LogLines);
        w.U16(Version);
        w.Str(Code);
        w.U8((uint8_t)i);
        w.U8((uint8_t)(Parts.size() < 255 ? Parts.size() : 255));
        w.Bytes(Parts[i].data(), Parts[i].size()); // the rest of the packet
        Send(To, Packet);
    }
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

bool CMatchServer::RoomForLobby(const NetAddress & From) const
{
    if (m_Hosts.size() >= MaxLobbies)
    {
        return false;
    }
    size_t FromThere = 0;
    for (std::map<std::string, HOST>::const_iterator i = m_Hosts.begin(); i != m_Hosts.end(); ++i)
    {
        FromThere += i->second.Public.Ip == From.Ip ? 1 : 0;
    }
    return FromThere < MaxLobbiesPerAddress;
}

bool CMatchServer::RoomForRelay(const NetAddress & Joiner) const
{
    if (m_Relays.size() >= MaxRelays)
    {
        return false;
    }
    size_t FromThere = 0;
    for (std::map<uint32_t, RELAY>::const_iterator i = m_Relays.begin(); i != m_Relays.end(); ++i)
    {
        FromThere += i->second.Joiner.Ip == Joiner.Ip ? 1 : 0;
    }
    return FromThere < MaxRelaysPerAddress;
}

bool CMatchServer::OverLimit(const RATE & Rate, uint32_t Limit, double Now)
{
    return Rate.Count >= Limit && Now - Rate.WindowStartUs <= 60000000.0;
}

bool CMatchServer::Allow(RATE & Rate, uint32_t Limit, double Now)
{
    if (Rate.Count == 0 || Now - Rate.WindowStartUs > 60000000.0)
    {
        Rate.WindowStartUs = Now;
        Rate.Count = 0;
    }
    Rate.Count++;
    return Rate.Count <= Limit;
}

CMatchServer::GUESSES * CMatchServer::GuessesFor(uint32_t Ip)
{
    std::map<uint32_t, GUESSES>::iterator Found = m_Guesses.find(Ip);
    if (Found != m_Guesses.end())
    {
        return &Found->second;
    }
    if (m_Guesses.size() >= MaxTrackedAddresses)
    {
        return nullptr;
    }
    return &m_Guesses[Ip];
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
                Log(i->first, "forgot " + i->first + " (no keepalive from its host for 30 s)");
                i = m_Hosts.erase(i);
            }
            else
            {
                ++i;
            }
        }
        for (std::map<uint32_t, RELAY>::iterator i = m_Relays.begin(); i != m_Relays.end();)
        {
            if (Now - i->second.LastUs > RelayIdleMs * 1000.0)
            {
                EndRelay(i->second, "quiet for 60 s", Now);
                i = m_Relays.erase(i);
            }
            else
            {
                ++i;
            }
        }
        for (std::map<uint32_t, GUESSES>::iterator i = m_Guesses.begin(); i != m_Guesses.end();)
        {
            const GUESSES & Guesses = i->second;
            bool Quiet = Now - Guesses.Misses.WindowStartUs > 60000000.0 && Now - Guesses.Joins.WindowStartUs > 60000000.0 && Now - Guesses.LogRequests.WindowStartUs > 60000000.0;
            i = Quiet ? m_Guesses.erase(i) : ++i;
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
        GUESSES * Tracked = GuessesFor(From.Ip);
        if (Tracked == nullptr)
        {
            return;
        }
        GUESSES & Guesses = *Tracked;
        if (Guesses.LastVersionLogUs == 0 || Now - Guesses.LastVersionLogUs > 60000000.0)
        {
            Guesses.LastVersionLogUs = Now;
            Log("", "refused a player whose game speaks server protocol " + std::to_string(PeerVersion) + " (this server: " + std::to_string((int)Version) + ")");
        }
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
        if (Relay.FirstUsedUs == 0)
        {
            Relay.FirstUsedUs = Now;
            Log(Relay.Code, "relay for " + Relay.Code + " in use (direct packets didn't get through, or a player hides their address)");
        }
        (From == Relay.Host ? Relay.ToJoiner : Relay.ToHost) += 1;
        Relay.Bytes += Size;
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
        // The fingerprint alone doesn't prove it's the host: every joiner
        // is told it. So a live code only follows its host to a new port on
        // the same internet address; from anywhere else it's a new lobby.
        std::map<std::string, HOST>::iterator Found = m_Hosts.find(Code);
        bool IsNew = Found == m_Hosts.end();
        if (!IsCodeShape(Code) || (!IsNew && (Found->second.Fingerprint != Fingerprint || Found->second.Public.Ip != From.Ip)))
        {
            Code = std::string();
            IsNew = true;
        }
        if (IsNew && !RoomForLobby(From))
        {
            Refuse(From, "The connect-code server is full right now. Try again in a minute.");
            return;
        }
        if (IsNew && Code.empty())
        {
            Code = NewCode();
        }
        if (IsNew)
        {
            Log(Code, "registered " + Code + ((Flags & Flag_HideAddress) != 0 ? " (host hides its address)" : ""));
        }
        else if (Found->second.Public != From)
        {
            Log(Code, "host of " + Code + (Found->second.Public.Ip != From.Ip ? " moved to a new internet address" : " came from a new port (its router remapped it)"));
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
            Log(Code, "closed " + Code + " (lobby full or host left)");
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
        GUESSES * Tracked = GuessesFor(From.Ip);
        if (Tracked == nullptr)
        {
            return;
        }
        GUESSES & Guesses = *Tracked;
        bool Shaped = IsCodeShape(Code);
        std::map<std::string, HOST>::iterator Found = Shaped ? m_Hosts.find(Code) : m_Hosts.end();
        // Only wrong guesses use up the low limit (finding a code by
        // guessing is what it stops); an address that ran out of guesses is
        // refused for the rest of the minute, even with a right code
        bool Miss = Found == m_Hosts.end();
        if (Miss ? !Allow(Guesses.Misses, LookupsPerMinute, Now) : (OverLimit(Guesses.Misses, LookupsPerMinute, Now) || !Allow(Guesses.Joins, JoinsPerMinute, Now)))
        {
            const RATE & Over = Miss || OverLimit(Guesses.Misses, LookupsPerMinute, Now) ? Guesses.Misses : Guesses.Joins;
            if (Over.Count == (Miss ? LookupsPerMinute : JoinsPerMinute) + 1)
            {
                Log(Shaped ? Code : std::string(), "too many code lookups from one address; refused " + (Shaped ? Code : std::string("a lookup")) + " and later tries for a minute");
            }
            Refuse(From, "Too many tries. Wait a minute, then join again.");
            return;
        }
        if (!Shaped)
        {
            // Nothing from the packet goes into the log unless it's a code
            Refuse(From, "That isn't a connect code. Check it with the host.");
            return;
        }
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        if (Found == m_Hosts.end())
        {
            w.U8(Pkt_NotFound);
            w.U16(Version);
            w.Str(Code);
            w.Str("No lobby has that code. Check it with the host; codes stop working when the host leaves.");
            Send(From, Packet);
            Log(Code, "lookup for " + Code + ": no such lobby");
            return;
        }
        const HOST & Host = Found->second;
        // A relay between the two, for routers that block direct packets
        if (!RoomForRelay(From))
        {
            Log(Code, "lookup for " + Code + ": all relays busy");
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
        Relay.Code = Code;
        Relay.LastUs = Now;
        Relay.FirstUsedUs = 0;
        Relay.ToJoiner = Relay.ToHost = Relay.Bytes = 0;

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
        Log(Code, "introduced a player to " + Code + (Hide ? " (addresses hidden, relay only)" : "") + (From.Ip == Host.Public.Ip ? " (same internet address as the host)" : ""));
        return;
    }

    if (Type == Pkt_LogRequest)
    {
        std::string Code = r.Str();
        if (r.Bad() || !IsCodeShape(Code))
        {
            return;
        }
        GUESSES * Tracked = GuessesFor(From.Ip);
        if (Tracked == nullptr)
        {
            return;
        }
        if (!Allow(Tracked->LogRequests, LogRequestsPerMinute, Now))
        {
            return;
        }
        SendLog(From, Code);
    }
}

std::vector<std::string> NetplayMatch::FindCodes(const std::string & Text)
{
    std::vector<std::string> Codes;
    for (size_t i = 0; i + 9 <= Text.size(); i++)
    {
        std::string Candidate = Text.substr(i, 9);
        bool Edge = (i == 0 || !isalnum((unsigned char)Text[i - 1])) && (i + 9 == Text.size() || !isalnum((unsigned char)Text[i + 9]));
        if (Edge && IsCodeShape(Candidate))
        {
            std::vector<std::string>::iterator Seen = std::find(Codes.begin(), Codes.end(), Candidate);
            if (Seen != Codes.end())
            {
                Codes.erase(Seen);
            }
            Codes.push_back(Candidate);
        }
    }
    return Codes;
}

std::string NetplayMatch::FetchServerLog(const NetAddress & Server, const std::vector<std::string> & Codes, int WaitMs)
{
    if (Codes.empty())
    {
        return "No connect codes in the logs, so nothing to ask the server.\n";
    }
    CUdpSocket Socket;
    if (!Socket.Open(0))
    {
        return "Could not open a network port: " + Socket.LastError() + "\n";
    }
    // Per code: the parts received so far
    std::map<std::string, std::vector<std::string>> Parts;
    for (size_t i = 0; i < Codes.size(); i++)
    {
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(Pkt_LogRequest);
        w.U16(Version);
        w.Str(Codes[i]);
        Socket.SendTo(Server, Packet.data(), Packet.size());
    }
    std::chrono::steady_clock::time_point Until = std::chrono::steady_clock::now() + std::chrono::milliseconds(WaitMs);
    for (;;)
    {
        int Left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(Until - std::chrono::steady_clock::now()).count();
        bool Complete = Parts.size() == Codes.size();
        for (std::map<std::string, std::vector<std::string>>::iterator i = Parts.begin(); Complete && i != Parts.end(); ++i)
        {
            for (size_t p = 0; p < i->second.size(); p++)
            {
                Complete = Complete && !i->second[p].empty();
            }
        }
        if (Complete || Left <= 0)
        {
            break;
        }
        Socket.Wait(Left);
        uint8_t Buffer[1500];
        NetAddress From;
        int Got;
        while ((Got = Socket.RecvFrom(From, Buffer, sizeof(Buffer))) >= 0)
        {
            CNetReader r(Buffer, (size_t)Got);
            if (From != Server || r.U8() != Pkt_LogLines || r.U16() != Version)
            {
                continue;
            }
            std::string Code = r.Str();
            uint8_t Part = r.U8(), Count = r.U8();
            std::string Lines((const char *)Buffer + (Got - r.Remaining()), r.Remaining());
            if (r.Bad() || Count == 0 || Part >= Count || std::find(Codes.begin(), Codes.end(), Code) == Codes.end())
            {
                continue;
            }
            std::vector<std::string> & Have = Parts[Code];
            Have.resize(Count);
            // A missing part stays empty; a code with no lines comes as one empty part
            Have[Part] = Lines.empty() ? std::string("(nothing logged about this code)\n") : Lines;
        }
    }
    std::string Out;
    for (size_t i = 0; i < Codes.size(); i++)
    {
        Out += "== " + Codes[i] + " ==\n";
        std::map<std::string, std::vector<std::string>>::iterator Found = Parts.find(Codes[i]);
        if (Found == Parts.end())
        {
            Out += "(no answer; the server may be offline or need its one-time update)\n";
            continue;
        }
        for (size_t p = 0; p < Found->second.size(); p++)
        {
            Out += Found->second[p].empty() ? std::string("(a part of this log was lost on the way)\n") : Found->second[p];
        }
    }
    return Out;
}
