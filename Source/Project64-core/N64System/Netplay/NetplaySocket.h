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

// What kind of address this is, for logs that must not show addresses:
// "this PC", "home network", "carrier NAT" (100.64.x.x, shared by many
// homes; direct connections rarely work), "internet", "hidden" (relay only)
const char * NetAddressKind(const NetAddress & Address);
// Replaces every IPv4 address in the text by its kind ("<home network>:51064")
std::string NetplayScrubAddresses(const std::string & Text);

// Netplay diagnostics log: one line per event, UTC time first, appended to
// a text file the player can send with a bug report. Addresses are scrubbed.
// Does nothing until a file is opened. Safe from any thread.
void NetplayLogOpen(const std::string & Path);
// Log files that are always written (never only on request) stay small:
// past MaxBytes, only the newest half is kept, starting at a whole line.
void NetplayTrimFile(const std::string & Path, long MaxBytes);
// Trims the file (as above), then appends Text. False if it can't be written.
bool NetplayAppendFile(const std::string & Path, const std::string & Text, long MaxBytes);
void NetplayLog(const char * Format, ...)
#ifdef __GNUC__
    __attribute__((format(printf, 1, 2)))
#endif
    ;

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
