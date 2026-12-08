#pragma once
// Thin non-blocking UDP socket (IPv4) for netplay. Winsock on Windows, BSD
// sockets elsewhere, so the transport can be tested on Linux.
#include <stdint.h>
#include <string>
#include <vector>

struct NetAddress
{
    uint32_t Ip = 0; // host byte order, 127.0.0.1 = 0x7F000001
    uint16_t Port = 0;

    bool Valid() const
    {
        return Ip != 0 && Port != 0;
    }
    bool operator==(const NetAddress & o) const
    {
        return Ip == o.Ip && Port == o.Port;
    }
    bool operator!=(const NetAddress & o) const
    {
        return !(*this == o);
    }
    std::string ToString() const;
};

// "192.168.1.20", "192.168.1.20:51064", "localhost:51064" or a host name.
// The port is DefaultPort when the text has none. Resolves names (blocking).
bool NetParseAddress(const std::string & Text, uint16_t DefaultPort, NetAddress & Out);

// This PC's IPv4 addresses on its local networks, best guess first (private
// LAN ranges before others, loopback left out).
std::vector<std::string> NetLocalAddresses();

class CUdpSocket
{
public:
    CUdpSocket();
    ~CUdpSocket();

    // Port 0 picks any free port
    bool Open(uint16_t Port);
    void Close();
    bool IsOpen() const;
    uint16_t LocalPort() const;

    bool SendTo(const NetAddress & To, const void * Data, size_t Size);
    // Returns the packet size, or -1 when nothing is waiting
    int RecvFrom(NetAddress & From, void * Buffer, size_t Capacity);
    // Waits up to TimeoutMs for a packet to arrive. Returns true if one is waiting.
    bool Wait(int TimeoutMs);

    const std::string & LastError() const
    {
        return m_LastError;
    }

private:
    CUdpSocket(const CUdpSocket &);
    CUdpSocket & operator=(const CUdpSocket &);

    intptr_t m_Socket;
    uint16_t m_Port;
    std::string m_LastError;
};
