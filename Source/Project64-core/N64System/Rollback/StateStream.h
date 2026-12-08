#pragma once
// Minimal in-memory byte stream used by the rollback prototype.
// No compression, no file IO: snapshots must be cheap enough to take every frame.
#include <stdint.h>
#include <string.h>
#include <vector>

class CStateWriter
{
public:
    explicit CStateWriter(std::vector<uint8_t> & Buffer) :
        m_Buffer(Buffer)
    {
        m_Buffer.clear();
    }

    void Write(const void * Data, size_t Size)
    {
        size_t Pos = m_Buffer.size();
        m_Buffer.resize(Pos + Size); // capacity is reused between frames, so this rarely allocates
        memcpy(m_Buffer.data() + Pos, Data, Size);
    }

    template <typename T>
    void Value(const T & v)
    {
        Write(&v, sizeof(T));
    }

private:
    CStateWriter();
    CStateWriter & operator=(const CStateWriter &);

    std::vector<uint8_t> & m_Buffer;
};

class CStateReader
{
public:
    CStateReader(const uint8_t * Data, size_t Size) :
        m_Data(Data),
        m_Size(Size),
        m_Pos(0),
        m_Overrun(false)
    {
    }

    void Read(void * Data, size_t Size)
    {
        if (m_Pos + Size > m_Size)
        {
            m_Overrun = true;
            memset(Data, 0, Size);
            return;
        }
        memcpy(Data, m_Data + m_Pos, Size);
        m_Pos += Size;
    }

    // Returns a pointer into the buffer and advances, so large blocks (RDRAM) can be diffed in place
    const uint8_t * Skip(size_t Size)
    {
        if (m_Pos + Size > m_Size)
        {
            m_Overrun = true;
            return nullptr;
        }
        const uint8_t * p = m_Data + m_Pos;
        m_Pos += Size;
        return p;
    }

    template <typename T>
    void Value(T & v)
    {
        Read(&v, sizeof(T));
    }

    bool Overrun() const
    {
        return m_Overrun;
    }

private:
    CStateReader();
    CStateReader & operator=(const CStateReader &);

    const uint8_t * m_Data;
    size_t m_Size;
    size_t m_Pos;
    bool m_Overrun;
};
