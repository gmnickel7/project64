#pragma once
// Little-endian byte writer and reader for netplay packets. Header only and
// free of Windows code so the netplay tests build on any platform.
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

class CNetWriter
{
public:
    explicit CNetWriter(std::vector<uint8_t> & Buffer) :
        m_Buffer(Buffer)
    {
    }

    void U8(uint8_t v)
    {
        m_Buffer.push_back(v);
    }
    void U16(uint16_t v)
    {
        U8((uint8_t)v);
        U8((uint8_t)(v >> 8));
    }
    void U32(uint32_t v)
    {
        U16((uint16_t)v);
        U16((uint16_t)(v >> 16));
    }
    void U64(uint64_t v)
    {
        U32((uint32_t)v);
        U32((uint32_t)(v >> 32));
    }
    void Bytes(const void * Data, size_t Size)
    {
        const uint8_t * p = (const uint8_t *)Data;
        m_Buffer.insert(m_Buffer.end(), p, p + Size);
    }
    // Strings are cut to 255 bytes
    void Str(const std::string & s)
    {
        size_t Len = s.size() > 255 ? 255 : s.size();
        U8((uint8_t)Len);
        Bytes(s.data(), Len);
    }

private:
    CNetWriter & operator=(const CNetWriter &);
    std::vector<uint8_t> & m_Buffer;
};

class CNetReader
{
public:
    CNetReader(const uint8_t * Data, size_t Size) :
        m_Data(Data),
        m_Size(Size),
        m_Pos(0),
        m_Bad(false)
    {
    }
    explicit CNetReader(const std::vector<uint8_t> & Data) :
        m_Data(Data.data()),
        m_Size(Data.size()),
        m_Pos(0),
        m_Bad(false)
    {
    }

    uint8_t U8()
    {
        if (m_Pos + 1 > m_Size)
        {
            m_Bad = true;
            return 0;
        }
        return m_Data[m_Pos++];
    }
    uint16_t U16()
    {
        uint16_t Lo = U8();
        return (uint16_t)(Lo | (U8() << 8));
    }
    uint32_t U32()
    {
        uint32_t Lo = U16();
        return Lo | ((uint32_t)U16() << 16);
    }
    uint64_t U64()
    {
        uint64_t Lo = U32();
        return Lo | ((uint64_t)U32() << 32);
    }
    bool Bytes(void * Out, size_t Size)
    {
        // Compared this way so a huge Size can't wrap around
        if (Size > Remaining())
        {
            m_Bad = true;
            return false;
        }
        memcpy(Out, m_Data + m_Pos, Size);
        m_Pos += Size;
        return true;
    }
    std::string Str()
    {
        size_t Len = U8();
        if (Len > Remaining())
        {
            m_Bad = true;
            return std::string();
        }
        std::string s((const char *)m_Data + m_Pos, Len);
        m_Pos += Len;
        return s;
    }
    size_t Remaining() const
    {
        return m_Pos <= m_Size ? m_Size - m_Pos : 0;
    }
    bool Bad() const
    {
        return m_Bad;
    }

private:
    const uint8_t * m_Data;
    size_t m_Size;
    size_t m_Pos;
    bool m_Bad;
};
