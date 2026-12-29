// ARM9 BIOS calls (SWI) in C. The BIOS keeps r2, r11, r12 and lr; results come back
// in r0, r1 and r3.
#include "machine.h"

#include <cstdio>
#include <vector>

namespace rt {
namespace {

uint32_t check_flags_addr() { return (M->ARM9.DTCMSetting & 0xFFFFF000u) + 0x3FF8; }

// SWI 04h IntrWait / 05h VBlankIntrWait. The NDS9 BIOS always halts at least once
// before looking at the flags the game's IRQ handler sets at [DTCM+3FF8h].
void intr_wait(CPU *cpu, uint32_t discard, uint32_t mask) {
    M->ARM9Write32(0x04000208, 1);   // IME = 1
    uint32_t fa = check_flags_addr();
    if (discard) WR32(cpu, fa, RD32(cpu, fa) & ~mask);
    for (;;) {
        halt_until_irq(cpu);
        check_irq(cpu);
        uint32_t f = RD32(cpu, fa);
        if (f & mask) {
            WR32(cpu, fa, f & ~mask);
            return;
        }
    }
}

uint32_t crc16(CPU *cpu, uint32_t crc, uint32_t addr, uint32_t len) {
    crc &= 0xFFFF;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= RD8(cpu, addr + i);
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ ((crc & 1) ? 0xA001 : 0);
    }
    return crc;
}

void cpu_set(CPU *cpu, uint32_t src, uint32_t dst, uint32_t ctl) {
    uint32_t count = ctl & 0x1FFFFF;
    bool fill = ctl & (1u << 24);
    if (ctl & (1u << 26)) {
        src &= ~3u; dst &= ~3u;
        uint32_t v = fill ? RD32(cpu, src) : 0;
        for (uint32_t i = 0; i < count; i++) {
            if (!fill) v = RD32(cpu, src + 4 * i);
            WR32(cpu, dst + 4 * i, v);
        }
    } else {
        src &= ~1u; dst &= ~1u;
        uint32_t v = fill ? RD16(cpu, src) : 0;
        for (uint32_t i = 0; i < count; i++) {
            if (!fill) v = RD16(cpu, src + 2 * i);
            WR16(cpu, dst + 2 * i, v);
        }
    }
    cpu->cycles += count;
}

void cpu_fast_set(CPU *cpu, uint32_t src, uint32_t dst, uint32_t ctl) {
    uint32_t count = ((ctl & 0x1FFFFF) + 7) & ~7u;
    bool fill = ctl & (1u << 24);
    src &= ~3u; dst &= ~3u;
    uint32_t v = fill ? RD32(cpu, src) : 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!fill) v = RD32(cpu, src + 4 * i);
        WR32(cpu, dst + 4 * i, v);
    }
    cpu->cycles += count / 2;
}

void bit_unpack(CPU *cpu, uint32_t src, uint32_t dst, uint32_t info) {
    uint32_t len = RD16(cpu, info);
    uint32_t sw = RD8(cpu, info + 2), dw = RD8(cpu, info + 3);
    uint32_t off = RD32(cpu, info + 4);
    bool zero = off >> 31;
    off &= 0x7FFFFFFF;
    if (sw == 0 || sw > 8 || dw == 0 || dw > 32) return;
    uint32_t out = 0, outbits = 0;
    uint32_t smask = (1u << sw) - 1;
    dst &= ~3u;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t byte = RD8(cpu, src + i);
        for (uint32_t b = 0; b < 8; b += sw) {
            uint32_t v = (byte >> b) & smask;
            if (v || zero) v += off;
            if (dw < 32) v &= (1u << dw) - 1;
            out |= v << outbits;
            outbits += dw;
            if (outbits >= 32) {
                WR32(cpu, dst, out);
                dst += 4;
                out = 0;
                outbits = 0;
            }
        }
    }
}

// Byte source for the decompressors: plain memory, or the game's read callbacks
// (NDS "ReadByCallback" variants: r2 = parameter, r3 = callback table).
struct Source {
    CPU *cpu;
    uint32_t addr;
    uint32_t cb = 0;      // MIReadStreamCallbacks*, 0 = read memory directly
    uint32_t param = 0;
    uint32_t dst = 0;

    uint32_t call(uint32_t fn, uint32_t r0, uint32_t r1 = 0, uint32_t r2 = 0) {
        cpu->r[0] = r0; cpu->r[1] = r1; cpu->r[2] = r2;
        call_guest(cpu, fn);
        return cpu->r[0];
    }
    // header word; negative = error from the open callback
    int32_t open() {
        uint32_t h;
        if (cb) h = call(RD32(cpu, cb + 0), addr, dst, param);
        else h = RD32(cpu, addr & ~3u);
        addr += 4;
        return (int32_t)h;
    }
    uint32_t u8() {
        uint32_t v = cb ? call(RD32(cpu, cb + 8), addr) & 0xFF : RD8(cpu, addr);
        addr += 1;
        return v;
    }
    uint32_t u32() {
        uint32_t v = cb ? call(RD32(cpu, cb + 16), addr) : RD32(cpu, addr & ~3u);
        addr += 4;
        return v;
    }
    int32_t close(int32_t size) {
        if (!cb) return size;
        uint32_t fn = RD32(cpu, cb + 4);
        if (!fn) return size;
        int32_t r = (int32_t)call(fn, addr);
        return r < 0 ? r : size;
    }
};

// Write the decompressed bytes with the access width the BIOS function uses.
void store(CPU *cpu, uint32_t dst, const std::vector<uint8_t> &out, int width) {
    if (width == 1) {
        for (size_t i = 0; i < out.size(); i++) WR8(cpu, dst + i, out[i]);
    } else if (width == 2) {
        for (size_t i = 0; i + 1 < out.size(); i += 2) WR16(cpu, dst + i, out[i] | (out[i + 1] << 8));
    } else {
        for (size_t i = 0; i + 3 < out.size(); i += 4)
            WR32(cpu, dst + i, out[i] | (out[i + 1] << 8) | (out[i + 2] << 16) | ((uint32_t)out[i + 3] << 24));
    }
    cpu->cycles += out.size();
}

int32_t lz77(Source &s, uint32_t dst, int width) {
    int32_t h = s.open();
    if (h < 0) return h;
    uint32_t size = (uint32_t)h >> 8;
    std::vector<uint8_t> out;
    out.reserve(size);
    while (out.size() < size) {
        uint32_t flags = s.u8();
        for (int b = 0; b < 8 && out.size() < size; b++, flags <<= 1) {
            if (flags & 0x80) {
                uint32_t b0 = s.u8(), b1 = s.u8();
                uint32_t disp = (((b0 & 0xF) << 8) | b1) + 1;
                uint32_t len = (b0 >> 4) + 3;
                for (uint32_t k = 0; k < len && out.size() < size; k++)
                    out.push_back(disp <= out.size() ? out[out.size() - disp] : 0);
            } else {
                out.push_back((uint8_t)s.u8());
            }
        }
    }
    store(s.cpu, dst, out, width);
    return s.close((int32_t)size);
}

int32_t rle(Source &s, uint32_t dst, int width) {
    int32_t h = s.open();
    if (h < 0) return h;
    uint32_t size = (uint32_t)h >> 8;
    std::vector<uint8_t> out;
    out.reserve(size);
    while (out.size() < size) {
        uint32_t flag = s.u8();
        if (flag & 0x80) {
            uint32_t len = (flag & 0x7F) + 3, v = s.u8();
            for (uint32_t k = 0; k < len && out.size() < size; k++) out.push_back((uint8_t)v);
        } else {
            uint32_t len = (flag & 0x7F) + 1;
            for (uint32_t k = 0; k < len && out.size() < size; k++) out.push_back((uint8_t)s.u8());
        }
    }
    store(s.cpu, dst, out, width);
    return s.close((int32_t)size);
}

int32_t huffman(Source &s, uint32_t dst, uint32_t treebuf) {
    int32_t h = s.open();
    if (h < 0) return h;
    uint32_t size = (uint32_t)h >> 8;
    uint32_t bits = h & 0xF;
    if (bits != 4 && bits != 8) bits = 8;
    uint32_t tsize = s.u8();
    std::vector<uint8_t> tree((tsize + 1) * 2);
    tree[0] = (uint8_t)tsize;
    for (size_t i = 1; i < tree.size(); i++) tree[i] = (uint8_t)s.u8();
    if (treebuf)
        for (size_t i = 0; i < tree.size(); i++) WR8(s.cpu, treebuf + i, tree[i]);
    // the bit stream starts word-aligned after the tree
    while ((s.addr & 3) && !s.cb) s.addr++;

    std::vector<uint8_t> out;
    out.reserve(size + 4);
    uint32_t outword = 0, outbits = 0;
    size_t node = 1;
    while (out.size() < size) {
        uint32_t word = s.u32();
        for (int b = 31; b >= 0 && out.size() < size; b--) {
            uint32_t bit = (word >> b) & 1;
            uint32_t n = tree[node];
            size_t child = (node & ~(size_t)1) + (n & 0x3F) * 2 + 2 + bit;
            bool leaf = n & (bit ? 0x40 : 0x80);
            if (child >= tree.size()) return s.close((int32_t)out.size());
            if (leaf) {
                outword |= (uint32_t)tree[child] << outbits;
                outbits += bits;
                if (outbits == 32) {
                    for (int k = 0; k < 4; k++) out.push_back((uint8_t)(outword >> (8 * k)));
                    outword = 0;
                    outbits = 0;
                }
                node = 1;
            } else {
                node = child;
            }
        }
    }
    store(s.cpu, dst, out, 4);
    return s.close((int32_t)size);
}

}  // namespace
}  // namespace rt

using namespace rt;

extern "C" void rt_swi(CPU *cpu, uint32_t num) {
    const uint32_t keep2 = cpu->r[2], keep11 = cpu->r[11], keep12 = cpu->r[12], keep14 = cpu->r[14];
    cpu->cpsr = (cpu->cpsr & ~0x20u) | ((cpu->r[15] & 1) << 5);
    cpu->cycles += 8;
    uint32_t r0 = cpu->r[0], r1 = cpu->r[1], r2 = cpu->r[2], r3 = cpu->r[3];

    switch (num) {
    case 0x03:   // WaitByLoop
        cpu->cycles += (int64_t)(int32_t)r0 * 4;
        break;
    case 0x04:   // IntrWait
        if (watch_armed()) watch_event("IntrWait", r1);
        intr_wait(cpu, r0, r1);
        if (watch_armed()) watch_event("IntrWait done", r1);
        break;
    case 0x05:   // VBlankIntrWait
        if (watch_armed()) watch_event("VBlankIntrWait", 1);
        intr_wait(cpu, 1, 1);
        if (watch_armed()) watch_event("VBlankIntrWait done", 1);
        break;
    case 0x06:   // Halt
        if (watch_armed()) watch_event("Halt", 0);
        halt_until_irq(cpu);
        check_irq(cpu);
        if (watch_armed()) watch_event("Halt done", 0);
        break;
    case 0x09: {   // Div
        int32_t n = (int32_t)r0, d = (int32_t)r1;
        if (d == 0) {
            fprintf(stderr, "[rt] SWI Div by zero (%d)\n", n);
            cpu->r[0] = n < 0 ? 1 : (uint32_t)-1;
            cpu->r[1] = r0;
            cpu->r[3] = 1;
        } else if (n == INT32_MIN && d == -1) {
            cpu->r[0] = (uint32_t)INT32_MIN; cpu->r[1] = 0; cpu->r[3] = (uint32_t)INT32_MIN;
        } else {
            int32_t q = n / d;
            cpu->r[0] = (uint32_t)q;
            cpu->r[1] = (uint32_t)(n % d);
            cpu->r[3] = (uint32_t)(q < 0 ? -q : q);
        }
        cpu->cycles += 40;
        break;
    }
    case 0x0B:   // CpuSet
        cpu_set(cpu, r0, r1, r2);
        break;
    case 0x0C:   // CpuFastSet
        cpu_fast_set(cpu, r0, r1, r2);
        break;
    case 0x0D: {   // Sqrt
        uint32_t v = r0, res = 0, bit = 1u << 30;
        while (bit > v) bit >>= 2;
        while (bit) {
            if (v >= res + bit) { v -= res + bit; res = (res >> 1) + bit; }
            else res >>= 1;
            bit >>= 2;
        }
        cpu->r[0] = res;
        cpu->cycles += 40;
        break;
    }
    case 0x0E:   // GetCRC16
        cpu->r[0] = crc16(cpu, r0, r1, r2);
        break;
    case 0x0F:   // IsDebugger
        cpu->r[0] = 0;
        break;
    case 0x10:   // BitUnPack
        bit_unpack(cpu, r0, r1, r2);
        break;
    case 0x11: {   // LZ77UnCompReadNormalWrite8bit
        Source s{cpu, r0};
        lz77(s, r1, 1);
        break;
    }
    case 0x12: {   // LZ77UnCompReadByCallbackWrite16bit
        Source s{cpu, r0, r3, r2, r1};
        cpu->r[0] = (uint32_t)lz77(s, r1, 2);
        break;
    }
    case 0x13: {   // HuffUnCompReadByCallback (r2 = tree buffer)
        Source s{cpu, r0, r3, r2, r1};
        cpu->r[0] = (uint32_t)huffman(s, r1, r2);
        break;
    }
    case 0x14: {   // RLUnCompReadNormalWrite8bit
        Source s{cpu, r0};
        rle(s, r1, 1);
        break;
    }
    case 0x15: {   // RLUnCompReadByCallbackWrite16bit
        Source s{cpu, r0, r3, r2, r1};
        cpu->r[0] = (uint32_t)rle(s, r1, 2);
        break;
    }
    default:
        fatal("unsupported BIOS call SWI %02x (from %08x)", num, cpu->r[15]);
    }

    cpu->r[2] = keep2;
    cpu->r[11] = keep11;
    cpu->r[12] = keep12;
    cpu->r[14] = keep14;
    (void)r3;
}
