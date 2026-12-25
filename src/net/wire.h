// Buckshot Roulette 3DS - reading and writing messages, byte by byte (little endian).
//
// Reader never runs past the end: a short read gives zeros and clears ok, so a message is parsed in full and then
// accepted or refused once, with done().
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace br::net {

using Bytes = std::vector<uint8_t>;

struct Writer {
    Bytes b;
    void u8(unsigned v) { b.push_back((uint8_t)v); }
    void i8(int v) { b.push_back((uint8_t)(int8_t)v); }
    void u16(unsigned v) { u8(v); u8(v >> 8); }
    void u32(uint32_t v) { u16(v & 0xFFFF); u16(v >> 16); }
    void u64(uint64_t v) { u32((uint32_t)v); u32((uint32_t)(v >> 32)); }
    void raw(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
    void str(const std::string& s) { u8((unsigned)s.size()); raw((const uint8_t*)s.data(), s.size()); }   // to 255 bytes
};

struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    Reader(const uint8_t* data, size_t n) : p(data), end(data + n) {}
    explicit Reader(const Bytes& b) : Reader(b.data(), b.size()) {}
    size_t left() const { return (size_t)(end - p); }
    bool done() const { return ok && p == end; }

    uint8_t u8() {
        if (p == end) { ok = false; return 0; }
        return *p++;
    }
    int8_t i8() { return (int8_t)u8(); }
    uint16_t u16() { unsigned a = u8(); return (uint16_t)(a | u8() << 8); }
    uint32_t u32() { uint32_t a = u16(); return a | (uint32_t)u16() << 16; }
    uint64_t u64() { uint64_t a = u32(); return a | (uint64_t)u32() << 32; }
    bool flag() { uint8_t v = u8(); if (v > 1) ok = false; return v == 1; }
    // A number that must be below n.
    uint8_t below(unsigned n) { uint8_t v = u8(); if (v >= n) { ok = false; return 0; } return v; }
    Bytes raw(size_t n) {
        if (left() < n) { ok = false; p = end; return {}; }
        Bytes r(p, p + n);
        p += n;
        return r;
    }
    std::string str(size_t most) {
        const size_t n = u8();
        if (n > most || left() < n) { ok = false; p = end; return {}; }
        std::string s((const char*)p, n);
        p += n;
        return s;
    }
};

} // namespace br::net
