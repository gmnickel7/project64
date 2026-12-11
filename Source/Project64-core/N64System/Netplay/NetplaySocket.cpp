// Built without the precompiled header: winsock2.h must come before windows.h.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
// After winsock2.h (kept in its own block so include sorting can't move it)

#include <mswsock.h> // SIO_UDP_CONNRESET
#pragma comment(lib, "ws2_32.lib")
typedef int socklen_t;
#define NATIVE(s) ((SOCKET)(s))
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define NATIVE(s) ((int)(s))
#endif

#include "NetplaySocket.h"
#include <ctype.h>
#include <mutex>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace
{
#ifdef _WIN32
const intptr_t NoSocket = (intptr_t)INVALID_SOCKET;

bool StartSockets()
{
    static bool Started = false;
    if (!Started)
    {
        WSADATA Data;
        Started = WSAStartup(MAKEWORD(2, 2), &Data) == 0;
    }
    return Started;
}

std::string SocketError(const char * What)
{
    char Text[96];
    snprintf(Text, sizeof(Text), "%s failed (error %d)", What, WSAGetLastError());
    return Text;
}

void CloseSocket(intptr_t s)
{
    closesocket((SOCKET)s);
}
#else
const intptr_t NoSocket = -1;

bool StartSockets()
{
    return true;
}

std::string SocketError(const char * What)
{
    char Text[160];
    snprintf(Text, sizeof(Text), "%s failed (%s)", What, strerror(errno));
    return Text;
}

void CloseSocket(intptr_t s)
{
    close((int)s);
}
#endif

bool IsPrivateLan(uint32_t Ip)
{
    return (Ip >> 24) == 10 || (Ip >> 20) == ((172 << 4) | 1) || (Ip >> 16) == ((192 << 8) | 168);
}
} // namespace

std::string NetAddress::ToString() const
{
    char Text[32];
    snprintf(Text, sizeof(Text), "%u.%u.%u.%u:%u", (Ip >> 24) & 0xFF, (Ip >> 16) & 0xFF, (Ip >> 8) & 0xFF, Ip & 0xFF, Port);
    return Text;
}

bool NetParseAddress(const std::string & Text, uint16_t DefaultPort, NetAddress & Out)
{
    std::string Host;
    for (size_t i = 0; i < Text.size(); i++)
    {
        if (Text[i] != ' ' && Text[i] != '\t')
        {
            Host += Text[i];
        }
    }
    uint32_t Port = DefaultPort;
    size_t Colon = Host.rfind(':');
    if (Colon != std::string::npos)
    {
        std::string PortText = Host.substr(Colon + 1);
        Host = Host.substr(0, Colon);
        if (PortText.empty() || PortText.size() > 5 || PortText.find_first_not_of("0123456789") != std::string::npos)
        {
            return false;
        }
        Port = (uint32_t)atoi(PortText.c_str());
    }
    if (Host.empty() || Port == 0 || Port > 65535 || !StartSockets())
    {
        return false;
    }
    addrinfo Hints;
    memset(&Hints, 0, sizeof(Hints));
    Hints.ai_family = AF_INET;
    Hints.ai_socktype = SOCK_DGRAM;
    addrinfo * Result = nullptr;
    if (getaddrinfo(Host.c_str(), nullptr, &Hints, &Result) != 0 || Result == nullptr)
    {
        return false;
    }
    const sockaddr_in * Addr = (const sockaddr_in *)Result->ai_addr;
    Out.Ip = ntohl(Addr->sin_addr.s_addr);
    Out.Port = (uint16_t)Port;
    freeaddrinfo(Result);
    return Out.Ip != 0;
}

std::vector<std::string> NetLocalAddresses()
{
    std::vector<uint32_t> Found;
    if (StartSockets())
    {
#ifdef _WIN32
        char Name[256] = {0};
        if (gethostname(Name, sizeof(Name) - 1) == 0)
        {
            addrinfo Hints;
            memset(&Hints, 0, sizeof(Hints));
            Hints.ai_family = AF_INET;
            addrinfo * Result = nullptr;
            if (getaddrinfo(Name, nullptr, &Hints, &Result) == 0)
            {
                for (addrinfo * a = Result; a != nullptr; a = a->ai_next)
                {
                    Found.push_back(ntohl(((const sockaddr_in *)a->ai_addr)->sin_addr.s_addr));
                }
                freeaddrinfo(Result);
            }
        }
#else
        ifaddrs * List = nullptr;
        if (getifaddrs(&List) == 0)
        {
            for (ifaddrs * a = List; a != nullptr; a = a->ifa_next)
            {
                if (a->ifa_addr != nullptr && a->ifa_addr->sa_family == AF_INET)
                {
                    Found.push_back(ntohl(((const sockaddr_in *)a->ifa_addr)->sin_addr.s_addr));
                }
            }
            freeifaddrs(List);
        }
#endif
    }
    std::vector<std::string> Lan, Other;
    for (size_t i = 0; i < Found.size(); i++)
    {
        if ((Found[i] >> 24) == 127 || Found[i] == 0 || (Found[i] >> 16) == ((169 << 8) | 254))
        {
            continue;
        }
        NetAddress a;
        a.Ip = Found[i];
        std::string Text = a.ToString();
        Text = Text.substr(0, Text.rfind(':'));
        std::vector<std::string> & To = IsPrivateLan(Found[i]) ? Lan : Other;
        bool Seen = false;
        for (size_t j = 0; j < To.size(); j++)
        {
            Seen = Seen || To[j] == Text;
        }
        if (!Seen)
        {
            To.push_back(Text);
        }
    }
    Lan.insert(Lan.end(), Other.begin(), Other.end());
    return Lan;
}

CUdpSocket::CUdpSocket() :
    m_Socket(NoSocket),
    m_Port(0)
{
}

CUdpSocket::~CUdpSocket()
{
    Close();
}

bool CUdpSocket::IsOpen() const
{
    return m_Socket != NoSocket;
}

uint16_t CUdpSocket::LocalPort() const
{
    return m_Port;
}

bool CUdpSocket::Open(uint16_t Port)
{
    Close();
    if (!StartSockets())
    {
        m_LastError = "Network start-up failed";
        return false;
    }
    intptr_t s = (intptr_t)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == NoSocket)
    {
        m_LastError = SocketError("socket");
        return false;
    }
    sockaddr_in Addr;
    memset(&Addr, 0, sizeof(Addr));
    Addr.sin_family = AF_INET;
    Addr.sin_addr.s_addr = htonl(INADDR_ANY);
    Addr.sin_port = htons(Port);
    if (bind(NATIVE(s), (const sockaddr *)&Addr, sizeof(Addr)) != 0)
    {
        m_LastError = SocketError("bind");
        CloseSocket(s);
        return false;
    }
#ifdef _WIN32
    u_long NonBlocking = 1;
    ioctlsocket((SOCKET)s, FIONBIO, &NonBlocking);
    // Without this a packet sent before the other side is listening makes the
    // next receive fail with WSAECONNRESET
    BOOL ReportReset = FALSE;
    DWORD Returned = 0;
    WSAIoctl((SOCKET)s, SIO_UDP_CONNRESET, &ReportReset, sizeof(ReportReset), nullptr, 0, &Returned, nullptr, nullptr);
#else
    fcntl((int)s, F_SETFL, fcntl((int)s, F_GETFL, 0) | O_NONBLOCK);
#endif
    int BufferSize = 1 << 20;
    setsockopt(NATIVE(s), SOL_SOCKET, SO_RCVBUF, (const char *)&BufferSize, sizeof(BufferSize));
    setsockopt(NATIVE(s), SOL_SOCKET, SO_SNDBUF, (const char *)&BufferSize, sizeof(BufferSize));

    socklen_t Len = sizeof(Addr);
    getsockname(NATIVE(s), (sockaddr *)&Addr, &Len);
    m_Port = ntohs(Addr.sin_port);
    m_Socket = s;
    m_LastError.clear();
    return true;
}

void CUdpSocket::Close()
{
    if (m_Socket != NoSocket)
    {
        CloseSocket(m_Socket);
        m_Socket = NoSocket;
    }
    m_Port = 0;
}

bool CUdpSocket::SendTo(const NetAddress & To, const void * Data, size_t Size)
{
    if (m_Socket == NoSocket || !To.Valid())
    {
        return false;
    }
    sockaddr_in Addr;
    memset(&Addr, 0, sizeof(Addr));
    Addr.sin_family = AF_INET;
    Addr.sin_addr.s_addr = htonl(To.Ip);
    Addr.sin_port = htons(To.Port);
    return sendto(NATIVE(m_Socket), (const char *)Data, (int)Size, 0, (const sockaddr *)&Addr, sizeof(Addr)) == (int)Size;
}

int CUdpSocket::RecvFrom(NetAddress & From, void * Buffer, size_t Capacity)
{
    if (m_Socket == NoSocket)
    {
        return -1;
    }
    for (int Tries = 0; Tries < 16; Tries++)
    {
        sockaddr_in Addr;
        socklen_t Len = sizeof(Addr);
        int Got = (int)recvfrom(NATIVE(m_Socket), (char *)Buffer, (int)Capacity, 0, (sockaddr *)&Addr, &Len);
        if (Got >= 0)
        {
            From.Ip = ntohl(Addr.sin_addr.s_addr);
            From.Port = ntohs(Addr.sin_port);
            return Got;
        }
#ifdef _WIN32
        int Error = WSAGetLastError();
        if (Error == WSAECONNRESET || Error == WSAEMSGSIZE)
        {
            continue; // ICMP noise or an oversized packet: skip it
        }
#else
        if (errno == ECONNREFUSED || errno == EINTR)
        {
            continue;
        }
#endif
        return -1;
    }
    return -1;
}

bool CUdpSocket::Wait(int TimeoutMs)
{
    if (m_Socket == NoSocket)
    {
        return false;
    }
#ifdef _WIN32
    fd_set Read;
    FD_ZERO(&Read);
    FD_SET((SOCKET)m_Socket, &Read);
    timeval Timeout;
    Timeout.tv_sec = TimeoutMs / 1000;
    Timeout.tv_usec = (TimeoutMs % 1000) * 1000;
    return select(0, &Read, nullptr, nullptr, &Timeout) > 0;
#else
    pollfd p;
    p.fd = (int)m_Socket;
    p.events = POLLIN;
    p.revents = 0;
    return poll(&p, 1, TimeoutMs) > 0;
#endif
}

const char * NetAddressKind(const NetAddress & Address)
{
    uint32_t Ip = Address.Ip;
    if (Ip == 0x00000001)
    {
        return "hidden";
    }
    if ((Ip >> 24) == 127)
    {
        return "this PC";
    }
    if (IsPrivateLan(Ip) || (Ip >> 16) == ((169 << 8) | 254))
    {
        return "home network";
    }
    if ((Ip >> 22) == ((100 << 2) | 1))
    {
        return "carrier NAT";
    }
    return "internet";
}

std::string NetplayScrubAddresses(const std::string & Text)
{
    std::string Out;
    size_t i = 0;
    while (i < Text.size())
    {
        // A dotted quad that doesn't continue a longer number or word
        // (and not a version number like "Dev-4.0.0.133")
        bool Start = (Text[i] >= '0' && Text[i] <= '9') && (i == 0 || !(isalnum((unsigned char)Text[i - 1]) || Text[i - 1] == '.' || Text[i - 1] == '-'));
        if (Start)
        {
            uint32_t Ip = 0;
            size_t j = i;
            int Parts = 0;
            bool Ok = true;
            while (Parts < 4)
            {
                size_t Digits = 0;
                uint32_t Part = 0;
                while (j < Text.size() && Text[j] >= '0' && Text[j] <= '9' && Digits < 4)
                {
                    Part = Part * 10 + (Text[j] - '0');
                    j++;
                    Digits++;
                }
                if (Digits == 0 || Digits > 3 || Part > 255)
                {
                    Ok = false;
                    break;
                }
                Ip = (Ip << 8) | Part;
                Parts++;
                if (Parts < 4)
                {
                    if (j >= Text.size() || Text[j] != '.')
                    {
                        Ok = false;
                        break;
                    }
                    j++;
                }
            }
            if (Ok && (j == Text.size() || !(isalnum((unsigned char)Text[j]) || (Text[j] == '.' && j + 1 < Text.size() && isdigit((unsigned char)Text[j + 1])))))
            {
                NetAddress Address;
                Address.Ip = Ip;
                Out += std::string("<") + NetAddressKind(Address) + ">";
                i = j;
                continue;
            }
        }
        Out += Text[i];
        i++;
    }
    return Out;
}

namespace
{
std::mutex g_LogLock;
FILE * g_LogFile = nullptr;
} // namespace

void NetplayTrimFile(const std::string & Path, long MaxBytes)
{
    FILE * Old = fopen(Path.c_str(), "rb");
    if (Old == nullptr)
    {
        return;
    }
    fseek(Old, 0, SEEK_END);
    long Size = ftell(Old);
    if (Size <= MaxBytes)
    {
        fclose(Old);
        return;
    }
    std::string Keep((size_t)(MaxBytes / 2), '\0');
    fseek(Old, Size - (long)Keep.size(), SEEK_SET);
    Keep.resize(fread(&Keep[0], 1, Keep.size(), Old));
    fclose(Old);
    // Starts at a whole line
    size_t LineStart = Keep.find('\n');
    FILE * Trimmed = fopen(Path.c_str(), "wb");
    if (Trimmed != nullptr)
    {
        if (LineStart != std::string::npos)
        {
            fwrite(Keep.data() + LineStart + 1, 1, Keep.size() - LineStart - 1, Trimmed);
        }
        fclose(Trimmed);
    }
}

bool NetplayAppendFile(const std::string & Path, const std::string & Text, long MaxBytes)
{
    NetplayTrimFile(Path, MaxBytes);
    FILE * File = fopen(Path.c_str(), "ab");
    if (File == nullptr)
    {
        return false;
    }
    bool Ok = fwrite(Text.data(), 1, Text.size(), File) == Text.size();
    fclose(File);
    return Ok;
}

void NetplayLogOpen(const std::string & Path)
{
    std::lock_guard<std::mutex> Guard(g_LogLock);
    if (g_LogFile != nullptr)
    {
        fclose(g_LogFile);
        g_LogFile = nullptr;
    }
    if (Path.empty())
    {
        return;
    }
    // Kept small: past 1 MB, only the newest half stays
    NetplayTrimFile(Path, 1024 * 1024);
    g_LogFile = fopen(Path.c_str(), "ab");
}

void NetplayLog(const char * Format, ...)
{
    std::lock_guard<std::mutex> Guard(g_LogLock);
    if (g_LogFile == nullptr)
    {
        return;
    }
    char Text[2048];
    va_list Args;
    va_start(Args, Format);
    vsnprintf(Text, sizeof(Text), Format, Args);
    va_end(Args);

    time_t Now = time(nullptr);
    struct tm Utc;
#ifdef _WIN32
    gmtime_s(&Utc, &Now);
#else
    gmtime_r(&Now, &Utc);
#endif
    char Stamp[32];
    strftime(Stamp, sizeof(Stamp), "%Y-%m-%d %H:%M:%S", &Utc);
    std::string Line = NetplayScrubAddresses(Text);
    for (size_t i = 0; i < Line.size(); i++)
    {
        if (Line[i] == '\r' || Line[i] == '\n')
        {
            Line[i] = ' ';
        }
    }
    fprintf(g_LogFile, "%s UTC  %s\r\n", Stamp, Line.c_str());
    fflush(g_LogFile);
}
