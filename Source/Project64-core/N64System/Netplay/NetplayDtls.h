#pragma once
// Encryption for the netplay link: DTLS 1.2 with Mbed TLS, chosen over
// DTLS 1.3 because the libraries that have DTLS 1.3 are not
// GPLv2-compatible; move to 1.3 once Mbed TLS supports it.
//
// Each player makes a fresh key and self-signed certificate every session.
// There is no certificate authority: the handshake gives both sides each
// other's certificate fingerprint, and the connect-code server will vouch
// for fingerprints later. Until then direct-IP play is protected against
// eavesdropping and tampering on the way, but not against someone who can
// sit in the middle from the start; both players see the same "security
// code" and can compare it to rule that out.
//
// CNetplayLink owns one of these per connection and feeds it the datagrams
// that look like DTLS records (first byte 20-25, then 0xFE). Link packet
// types are 1-9, so the two never collide.
#include <functional>
#include <memory>
#include <stdint.h>
#include <string>
#include <vector>

class CNetplayDtls
{
public:
    enum Role
    {
        Role_Client, // the joiner
        Role_Server, // the host
    };
    typedef std::function<void(const uint8_t * Data, size_t Size)> SENDER;

    CNetplayDtls();
    ~CNetplayDtls();

    // Makes the key and certificate, so LocalFingerprint() can be given to the
    // connect-code server before the handshake. Start does it if needed.
    bool Prepare(std::string & Error);
    // Uses the same key and certificate as Source (already prepared), so
    // every connection a host makes shows the one fingerprint it gave the
    // connect-code server (4-player lobbies: one connection per joiner)
    bool PrepareLike(const CNetplayDtls & Source, std::string & Error);
    // Starts the handshake. Send is
    // called for every datagram DTLS wants on the wire.
    bool Start(Role Role, const SENDER & Send, std::string & Error);
    // A datagram from the peer. Decrypted application packets are appended
    // to Plain.
    void Feed(const uint8_t * Data, size_t Size, std::vector<std::vector<uint8_t>> & Plain);
    // Handshake retransmissions; call every few milliseconds
    void Poll();
    // Encrypts and sends one packet. False before the handshake is done.
    bool Send(const uint8_t * Data, size_t Size);
    // Polite close (close_notify)
    void Close();

    bool Ready() const;
    bool Failed() const;
    std::string Error() const;
    // SHA-256 of each side's certificate, hex
    std::string LocalFingerprint() const;
    std::string PeerFingerprint() const;
    // Both players see the same short code ("4F2A-91C3-..."), made from both
    // fingerprints
    std::string SecurityCode() const;
    // The cipher suite in use, for logs
    std::string CipherSuite() const;

    static bool IsDtlsRecord(const uint8_t * Data, size_t Size);

private:
    CNetplayDtls(const CNetplayDtls &);
    CNetplayDtls & operator=(const CNetplayDtls &);

    void Handshake();
    void Fail(const char * What, int Code);

    struct IMPL;
    std::unique_ptr<IMPL> m_Impl;
};
