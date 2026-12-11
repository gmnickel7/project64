#include "stdafx.h"

#include "NetplayDtls.h"
#include <chrono>
#include <mbedtls/chachapoly.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
// Mbed TLS reads its random seed with BCryptGenRandom
#pragma comment(lib, "bcrypt.lib")
#endif

namespace
{
const int Ciphersuites[] = {
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    0,
};

double NowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string Hex(const uint8_t * Data, size_t Size)
{
    static const char Digits[] = "0123456789ABCDEF";
    std::string Text;
    for (size_t i = 0; i < Size; i++)
    {
        Text += Digits[Data[i] >> 4];
        Text += Digits[Data[i] & 15];
    }
    return Text;
}
} // namespace

struct CNetplayDtls::IMPL
{
    mbedtls_entropy_context Entropy;
    mbedtls_ctr_drbg_context Random;
    mbedtls_pk_context Key;
    mbedtls_x509_crt Cert;
    mbedtls_ssl_config Config;
    mbedtls_ssl_context Ssl;

    SENDER Sender;
    const uint8_t * Incoming;
    size_t IncomingSize;
    bool Prepared;
    bool Started;
    bool Ready;
    bool Failed;
    std::string Error;
    std::string LocalFingerprint;
    std::string PeerFingerprint;

    // DTLS retransmission timer
    double TimerStartMs;
    uint32_t IntermediateMs;
    uint32_t FinalMs;

    IMPL() :
        Incoming(nullptr),
        IncomingSize(0),
        Prepared(false),
        Started(false),
        Ready(false),
        Failed(false),
        TimerStartMs(0),
        IntermediateMs(0),
        FinalMs(0)
    {
        mbedtls_entropy_init(&Entropy);
        mbedtls_ctr_drbg_init(&Random);
        mbedtls_pk_init(&Key);
        mbedtls_x509_crt_init(&Cert);
        mbedtls_ssl_config_init(&Config);
        mbedtls_ssl_init(&Ssl);
    }
    ~IMPL()
    {
        mbedtls_ssl_free(&Ssl);
        mbedtls_ssl_config_free(&Config);
        mbedtls_x509_crt_free(&Cert);
        mbedtls_pk_free(&Key);
        mbedtls_ctr_drbg_free(&Random);
        mbedtls_entropy_free(&Entropy);
    }

    static int BioSend(void * Context, const unsigned char * Data, size_t Size)
    {
        IMPL * This = (IMPL *)Context;
        if (This->Sender)
        {
            This->Sender(Data, Size);
        }
        return (int)Size;
    }
    static int BioRecv(void * Context, unsigned char * Data, size_t Size)
    {
        IMPL * This = (IMPL *)Context;
        if (This->Incoming == nullptr)
        {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        // One datagram per call, as DTLS expects
        size_t Copy = This->IncomingSize < Size ? This->IncomingSize : Size;
        memcpy(Data, This->Incoming, Copy);
        This->Incoming = nullptr;
        This->IncomingSize = 0;
        return (int)Copy;
    }
    static void SetTimer(void * Context, uint32_t Intermediate, uint32_t Final)
    {
        IMPL * This = (IMPL *)Context;
        This->IntermediateMs = Intermediate;
        This->FinalMs = Final;
        This->TimerStartMs = NowMs();
    }
    static int GetTimer(void * Context)
    {
        IMPL * This = (IMPL *)Context;
        if (This->FinalMs == 0)
        {
            return -1; // cancelled
        }
        double Elapsed = NowMs() - This->TimerStartMs;
        if (Elapsed >= This->FinalMs)
        {
            return 2;
        }
        return Elapsed >= This->IntermediateMs ? 1 : 0;
    }
    // No certificate authority: every certificate is accepted here and the
    // fingerprint is what identifies the peer
    static int Verify(void * /*Context*/, mbedtls_x509_crt * /*Cert*/, int /*Depth*/, uint32_t * Flags)
    {
        *Flags = 0;
        return 0;
    }
};

CNetplayDtls::CNetplayDtls() :
    m_Impl(new IMPL)
{
}

CNetplayDtls::~CNetplayDtls()
{
}

bool CNetplayDtls::IsDtlsRecord(const uint8_t * Data, size_t Size)
{
    // Content types 20-25, then version major 0xFE (DTLS)
    return Size >= 13 && Data[0] >= 20 && Data[0] <= 25 && Data[1] == 0xFE;
}

void CNetplayDtls::Fail(const char * What, int Code)
{
    char Text[160] = {0};
    mbedtls_strerror(Code, Text, sizeof(Text));
    m_Impl->Failed = true;
    m_Impl->Ready = false;
    char Message[256];
    snprintf(Message, sizeof(Message), "%s (%s, -0x%04X)", What, Text, (unsigned)-Code);
    m_Impl->Error = Message;
}

bool CNetplayDtls::Prepare(std::string & Error)
{
    IMPL & d = *m_Impl;
    if (d.Prepared)
    {
        return true;
    }
    if (d.Failed)
    {
        Error = d.Error;
        return false;
    }
    int Result = (int)psa_crypto_init();
    if (Result != 0)
    {
        Fail("Could not start the crypto library", Result);
        Error = d.Error;
        return false;
    }
    static const char Personal[] = "Rollback N64 netplay";
    Result = mbedtls_ctr_drbg_seed(&d.Random, mbedtls_entropy_func, &d.Entropy, (const unsigned char *)Personal, sizeof(Personal) - 1);
    if (Result == 0)
    {
        Result = mbedtls_pk_setup(&d.Key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    }
    if (Result == 0)
    {
        Result = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(d.Key), mbedtls_ctr_drbg_random, &d.Random);
    }
    if (Result != 0)
    {
        Fail("Could not make a key", Result);
        Error = d.Error;
        return false;
    }

    // A self-signed certificate for this session
    mbedtls_x509write_cert Writer;
    mbedtls_x509write_crt_init(&Writer);
    unsigned char Serial[16];
    mbedtls_ctr_drbg_random(&d.Random, Serial, sizeof(Serial));
    Serial[0] &= 0x7F; // positive
    mbedtls_x509write_crt_set_version(&Writer, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&Writer, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&Writer, &d.Key);
    mbedtls_x509write_crt_set_issuer_key(&Writer, &d.Key);
    Result = mbedtls_x509write_crt_set_serial_raw(&Writer, Serial, sizeof(Serial));
    if (Result == 0)
    {
        Result = mbedtls_x509write_crt_set_subject_name(&Writer, "CN=Rollback N64 player");
    }
    if (Result == 0)
    {
        Result = mbedtls_x509write_crt_set_issuer_name(&Writer, "CN=Rollback N64 player");
    }
    if (Result == 0)
    {
        Result = mbedtls_x509write_crt_set_validity(&Writer, "20200101000000", "20491231235959");
    }
    unsigned char Der[1024];
    int DerSize = Result == 0 ? mbedtls_x509write_crt_der(&Writer, Der, sizeof(Der), mbedtls_ctr_drbg_random, &d.Random) : Result;
    mbedtls_x509write_crt_free(&Writer);
    if (DerSize <= 0)
    {
        Fail("Could not make a certificate", DerSize);
        Error = d.Error;
        return false;
    }
    // The DER is written at the end of the buffer
    const unsigned char * DerStart = Der + sizeof(Der) - DerSize;
    Result = mbedtls_x509_crt_parse_der(&d.Cert, DerStart, (size_t)DerSize);
    if (Result != 0)
    {
        Fail("Could not read our certificate", Result);
        Error = d.Error;
        return false;
    }
    unsigned char Hash[32];
    mbedtls_sha256(DerStart, (size_t)DerSize, Hash, 0);
    d.LocalFingerprint = Hex(Hash, sizeof(Hash));
    d.Prepared = true;
    return true;
}

bool CNetplayDtls::PrepareLike(const CNetplayDtls & Source, std::string & Error)
{
    IMPL & d = *m_Impl;
    const IMPL & From = *Source.m_Impl;
    if (d.Prepared)
    {
        return true;
    }
    if (!From.Prepared)
    {
        Error = "the key to share is not ready";
        return false;
    }
    int Result = (int)psa_crypto_init();
    static const char Personal[] = "Rollback N64 netplay";
    if (Result == 0)
    {
        Result = mbedtls_ctr_drbg_seed(&d.Random, mbedtls_entropy_func, &d.Entropy, (const unsigned char *)Personal, sizeof(Personal) - 1);
    }
    unsigned char Der[512];
    int DerSize = Result == 0 ? mbedtls_pk_write_key_der(const_cast<mbedtls_pk_context *>(&From.Key), Der, sizeof(Der)) : Result;
    if (DerSize > 0)
    {
        // The DER is written at the end of the buffer
        Result = mbedtls_pk_parse_key(&d.Key, Der + sizeof(Der) - DerSize, (size_t)DerSize, nullptr, 0, mbedtls_ctr_drbg_random, &d.Random);
    }
    else
    {
        Result = DerSize;
    }
    mbedtls_platform_zeroize(Der, sizeof(Der));
    if (Result == 0)
    {
        Result = mbedtls_x509_crt_parse_der(&d.Cert, From.Cert.raw.p, From.Cert.raw.len);
    }
    if (Result != 0)
    {
        Fail("Could not share the key", Result);
        Error = d.Error;
        return false;
    }
    d.LocalFingerprint = From.LocalFingerprint;
    d.Prepared = true;
    return true;
}

bool CNetplayDtls::Start(Role Role, const SENDER & Send, std::string & Error)
{
    IMPL & d = *m_Impl;
    if (d.Started || !Prepare(Error))
    {
        if (d.Started)
        {
            Error = "already started";
        }
        return false;
    }
    d.Sender = Send;
    int Result = mbedtls_ssl_config_defaults(&d.Config, Role == Role_Server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_DATAGRAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (Result != 0)
    {
        Fail("Could not set up DTLS", Result);
        Error = d.Error;
        return false;
    }
    mbedtls_ssl_conf_rng(&d.Config, mbedtls_ctr_drbg_random, &d.Random);
    mbedtls_ssl_conf_min_tls_version(&d.Config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&d.Config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_ciphersuites(&d.Config, Ciphersuites);
    // Both sides send a certificate; Verify accepts it, the fingerprint names it
    mbedtls_ssl_conf_authmode(&d.Config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&d.Config, &d.Cert, nullptr);
    mbedtls_ssl_conf_verify(&d.Config, IMPL::Verify, nullptr);
    Result = mbedtls_ssl_conf_own_cert(&d.Config, &d.Cert, &d.Key);
    // Retransmit quickly: the link layer already proved the peer is there
    mbedtls_ssl_conf_handshake_timeout(&d.Config, 250, 8000);
#if defined(MBEDTLS_SSL_DTLS_HELLO_VERIFY) && defined(MBEDTLS_SSL_SRV_C)
    // No cookie round trip: the link's own hello already checked the address
    if (Role == Role_Server)
    {
        mbedtls_ssl_conf_dtls_cookies(&d.Config, nullptr, nullptr, nullptr);
    }
#endif
    if (Result == 0)
    {
        Result = mbedtls_ssl_setup(&d.Ssl, &d.Config);
    }
    if (Result != 0)
    {
        Fail("Could not set up DTLS", Result);
        Error = d.Error;
        return false;
    }
    if (Role == Role_Client)
    {
        // No host name to check: the certificate is self-signed and the
        // fingerprint names the peer
        mbedtls_ssl_set_hostname(&d.Ssl, nullptr);
    }
    mbedtls_ssl_set_bio(&d.Ssl, &d, IMPL::BioSend, IMPL::BioRecv, nullptr);
    mbedtls_ssl_set_timer_cb(&d.Ssl, &d, IMPL::SetTimer, IMPL::GetTimer);
    mbedtls_ssl_set_mtu(&d.Ssl, 1400);
    d.Started = true;
    Handshake(); // the client sends its hello now
    if (d.Failed)
    {
        Error = d.Error;
        return false;
    }
    return true;
}

void CNetplayDtls::Handshake()
{
    IMPL & d = *m_Impl;
    if (!d.Started || d.Ready || d.Failed)
    {
        return;
    }
    int Result = mbedtls_ssl_handshake(&d.Ssl);
    if (Result == 0)
    {
        const mbedtls_x509_crt * Peer = mbedtls_ssl_get_peer_cert(&d.Ssl);
        if (Peer == nullptr)
        {
            Fail("The other player sent no certificate", MBEDTLS_ERR_X509_CERT_VERIFY_FAILED);
            return;
        }
        unsigned char Hash[32];
        mbedtls_sha256(Peer->raw.p, Peer->raw.len, Hash, 0);
        d.PeerFingerprint = Hex(Hash, sizeof(Hash));
        d.Ready = true;
    }
    else if (Result != MBEDTLS_ERR_SSL_WANT_READ && Result != MBEDTLS_ERR_SSL_WANT_WRITE && Result != MBEDTLS_ERR_SSL_TIMEOUT)
    {
        Fail("The secure connection failed", Result);
    }
}

void CNetplayDtls::Feed(const uint8_t * Data, size_t Size, std::vector<std::vector<uint8_t>> & Plain)
{
    IMPL & d = *m_Impl;
    if (!d.Started || d.Failed)
    {
        return;
    }
    d.Incoming = Data;
    d.IncomingSize = Size;
    if (!d.Ready)
    {
        Handshake();
    }
    // A datagram can finish the handshake and also carry data; read until
    // this datagram is used up
    while (d.Ready && !d.Failed)
    {
        unsigned char Buffer[2048];
        int Got = mbedtls_ssl_read(&d.Ssl, Buffer, sizeof(Buffer));
        if (Got > 0)
        {
            Plain.push_back(std::vector<uint8_t>(Buffer, Buffer + Got));
            continue;
        }
        if (Got == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
        {
            Fail("The other player closed the secure connection", Got);
        }
        // WANT_READ: nothing more in this datagram. Anything else (a forged
        // or damaged record) is dropped by Mbed TLS without ending the session.
        break;
    }
    d.Incoming = nullptr;
    d.IncomingSize = 0;
}

void CNetplayDtls::Poll()
{
    if (!m_Impl->Ready)
    {
        Handshake();
    }
}

bool CNetplayDtls::Send(const uint8_t * Data, size_t Size)
{
    IMPL & d = *m_Impl;
    if (!d.Ready || d.Failed)
    {
        return false;
    }
    int Result = mbedtls_ssl_write(&d.Ssl, Data, Size);
    return Result == (int)Size;
}

void CNetplayDtls::Close()
{
    IMPL & d = *m_Impl;
    if (d.Ready && !d.Failed)
    {
        mbedtls_ssl_close_notify(&d.Ssl);
    }
    d.Ready = false;
}

bool CNetplayDtls::Ready() const
{
    return m_Impl->Ready;
}

bool CNetplayDtls::Failed() const
{
    return m_Impl->Failed;
}

std::string CNetplayDtls::Error() const
{
    return m_Impl->Error;
}

std::string CNetplayDtls::LocalFingerprint() const
{
    return m_Impl->LocalFingerprint;
}

std::string CNetplayDtls::PeerFingerprint() const
{
    return m_Impl->PeerFingerprint;
}

std::string CNetplayDtls::SecurityCode() const
{
    const IMPL & d = *m_Impl;
    if (d.PeerFingerprint.empty())
    {
        return "";
    }
    // The same on both sides: hash the two fingerprints in sorted order
    std::string Both = d.LocalFingerprint < d.PeerFingerprint ? d.LocalFingerprint + d.PeerFingerprint : d.PeerFingerprint + d.LocalFingerprint;
    unsigned char Hash[32];
    mbedtls_sha256((const unsigned char *)Both.data(), Both.size(), Hash, 0);
    std::string Text = Hex(Hash, 6);
    return Text.substr(0, 4) + "-" + Text.substr(4, 4) + "-" + Text.substr(8, 4);
}

std::string CNetplayDtls::CipherSuite() const
{
    const char * Name = m_Impl->Ready ? mbedtls_ssl_get_ciphersuite(&m_Impl->Ssl) : nullptr;
    return Name != nullptr ? Name : "";
}

// ---------------------------------------------------------------------------
// Direct joiner-to-joiner packets
// ---------------------------------------------------------------------------

static void MeshNonce(int FromPort, int ToPort, uint64_t Seq, uint8_t Nonce[12])
{
    Nonce[0] = (uint8_t)FromPort;
    Nonce[1] = (uint8_t)ToPort;
    Nonce[2] = 0x4D;
    Nonce[3] = 0x45;
    for (int i = 0; i < 8; i++)
    {
        Nonce[4 + i] = (uint8_t)(Seq >> (8 * i));
    }
}

void CNetplayDtls::SealMesh(const uint8_t Key[MeshKeySize], int FromPort, int ToPort, uint64_t Seq, const std::vector<uint8_t> & Plain, std::vector<uint8_t> & Packet)
{
    Packet.assign(MeshHeaderSize + Plain.size() + MeshTagSize, 0);
    Packet[0] = MeshPacketType;
    Packet[1] = (uint8_t)FromPort;
    Packet[2] = (uint8_t)ToPort;
    for (int i = 0; i < 8; i++)
    {
        Packet[3 + i] = (uint8_t)(Seq >> (8 * i));
    }
    uint8_t Nonce[12];
    MeshNonce(FromPort, ToPort, Seq, Nonce);
    mbedtls_chachapoly_context Ctx;
    mbedtls_chachapoly_init(&Ctx);
    mbedtls_chachapoly_setkey(&Ctx, Key);
    mbedtls_chachapoly_encrypt_and_tag(&Ctx, Plain.size(), Nonce, Packet.data(), MeshHeaderSize, Plain.data(), Packet.data() + MeshHeaderSize, Packet.data() + MeshHeaderSize + Plain.size());
    mbedtls_chachapoly_free(&Ctx);
}

bool CNetplayDtls::MeshHeader(const uint8_t * Packet, size_t Size, int & FromPort, int & ToPort, uint64_t & Seq)
{
    if (Size < (size_t)(MeshHeaderSize + MeshTagSize) || Packet[0] != MeshPacketType)
    {
        return false;
    }
    FromPort = Packet[1];
    ToPort = Packet[2];
    Seq = 0;
    for (int i = 0; i < 8; i++)
    {
        Seq |= (uint64_t)Packet[3 + i] << (8 * i);
    }
    return true;
}

bool CNetplayDtls::OpenMesh(const uint8_t Key[MeshKeySize], const uint8_t * Packet, size_t Size, std::vector<uint8_t> & Plain)
{
    int FromPort = 0, ToPort = 0;
    uint64_t Seq = 0;
    if (!MeshHeader(Packet, Size, FromPort, ToPort, Seq))
    {
        return false;
    }
    size_t PlainSize = Size - MeshHeaderSize - MeshTagSize;
    Plain.assign(PlainSize, 0);
    uint8_t Nonce[12];
    MeshNonce(FromPort, ToPort, Seq, Nonce);
    mbedtls_chachapoly_context Ctx;
    mbedtls_chachapoly_init(&Ctx);
    mbedtls_chachapoly_setkey(&Ctx, Key);
    int Result = mbedtls_chachapoly_auth_decrypt(&Ctx, PlainSize, Nonce, Packet, MeshHeaderSize, Packet + MeshHeaderSize + PlainSize, Packet + MeshHeaderSize, Plain.data());
    mbedtls_chachapoly_free(&Ctx);
    return Result == 0;
}
