#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace gb {
class Ppu {
public:
    std::array<std::uint32_t, 160 * 144> pixels{};

    void reset(bool color) {
        *this = Ppu{};
        cgb = color;
        pixels.fill(dmgColor(0));
    }
    int mode() const { return lcdOn() ? currentMode : 0; }
    std::uint64_t frameCount() const { return frames; }
    std::uint8_t takeInterrupts() {
        const auto result = pending;
        pending = 0;
        return result;
    }

    std::uint8_t read(std::uint16_t address) const {
        if (address >= 0x8000 && address <= 0x9fff)
            return mode() == 3 ? 0xff : vram[vramIndex(address)];
        if (address >= 0xfe00 && address <= 0xfe9f) {
            // At the transfer-to-HBlank edge a CPU read still sees the OAM lock.
            const bool lastTransferDot = mode() == 0 && dot != 0 && dot == hblankStart;
            return (oamBlocked() || lastTransferDot) ? 0xff : oam[address - 0xfe00];
        }
        switch (address) {
        case 0xff40: return lcdc;
        case 0xff41: return static_cast<std::uint8_t>(0x80 | statMask | (coincidence ? 4 : 0) | statReadMode());
        case 0xff42: return scy;
        case 0xff43: return scx;
        case 0xff44: return ly();
        case 0xff45: return lyc;
        case 0xff47: return bgp;
        case 0xff48: return obp0;
        case 0xff49: return obp1;
        case 0xff4a: return wy;
        case 0xff4b: return wx;
        case 0xff4f: return cgb ? static_cast<std::uint8_t>(0xfe | vbk) : 0xff;
        case 0xff68: return cgb ? static_cast<std::uint8_t>(0x40 | bcps) : 0xff;
        case 0xff69: return cgb && mode() != 3 ? bgPal[bcps & 63] : 0xff;
        case 0xff6a: return cgb ? static_cast<std::uint8_t>(0x40 | ocps) : 0xff;
        case 0xff6b: return cgb && mode() != 3 ? objPal[ocps & 63] : 0xff;
        case 0xff6c: return cgb ? static_cast<std::uint8_t>(0xfe | opri) : 0xff;
        default: return 0xff;
        }
    }

    void write(std::uint16_t address, std::uint8_t value) {
        if (address >= 0x8000 && address <= 0x9fff) {
            if (mode() != 3) vram[vramIndex(address)] = value;
            return;
        }
        if (address >= 0xfe00 && address <= 0xfe9f) {
            if (!oamBlocked()) oam[address - 0xfe00] = value;
            return;
        }
        switch (address) {
        case 0xff40: {
            const bool wasOn = lcdOn();
            lcdc = value;
            if (wasOn != lcdOn()) {
                dot = 0;
                line = 0;
                currentMode = 0;
                startupLine = lcdOn();
                windowLine = 0;
                windowYTriggered = lcdOn() && wy == 0;
                windowActive = false;
                selectedCount = 0;
                if (!lcdOn()) pixels.fill(dmgColor(0));
                refreshStat();
            }
            break;
        }
        case 0xff41: statMask = value & 0x78; refreshStat(); break;
        case 0xff42: scy = value; break;
        case 0xff43: scx = value; break;
        case 0xff45: lyc = value; refreshStat(); break;
        case 0xff47: bgp = value; break;
        case 0xff48: obp0 = value; break;
        case 0xff49: obp1 = value; break;
        case 0xff4a: wy = value; break;
        case 0xff4b: wx = value; break;
        case 0xff4f: if (cgb) vbk = value & 1; break;
        case 0xff68: if (cgb) bcps = value & 0xbf; break;
        case 0xff69: if (cgb) writePalette(bgPal, bcps, value); break;
        case 0xff6a: if (cgb) ocps = value & 0xbf; break;
        case 0xff6b: if (cgb) writePalette(objPal, ocps, value); break;
        case 0xff6c: if (cgb) opri = value & 1; break;
        default: break;
        }
    }

    void dmaOam(std::uint8_t index, std::uint8_t value) {
        if (index < oam.size()) oam[index] = value;
    }
    void dmaVram(std::uint16_t address, std::uint8_t value) {
        if (address >= 0x8000 && address <= 0x9fff) vram[vramIndex(address)] = value;
    }

    void tick() {
        if (!lcdOn()) return;
        ++dot;
        if (currentMode == 2) {
            if (dot == 1 && line == wy) windowYTriggered = true;
            if (!(dot & 1)) scanObject(static_cast<std::uint8_t>(dot / 2 - 1));
            if (dot == 80) beginTransfer();
        } else if (startupLine && dot == 80) {
            beginTransfer();
        } else if (currentMode == 3) {
            transferDot();
        }
        if ((line == 153 && dot == 4) || (!cgb && line == 144 && dot == 4)) refreshStat();
        if (dot != 456) return;
        dot = 0;
        startupLine = false;
        if (line == 153) {
            line = 0;
            windowLine = 0;
            windowYTriggered = false;
        } else {
            if (line < 144 && windowActive) ++windowLine;
            ++line;
        }
        selectedCount = 0;
        windowActive = false;
        if (line < 144) {
            currentMode = 2;
        } else {
            currentMode = 1;
            if (line == 144) {
                ++frames;
                pending |= 1;
            }
        }
        refreshStat();
    }

    bool validState() const {
        if (currentMode > 3 || dot >= 456 || hblankStart >= 456 || line >= 154 ||
            selectedCount > selected.size() ||
            fifoHead >= fifo.size() || fifoSize > fifo.size() || fetchClock >= 8 ||
            tileAddr >= vram.size() - 1 || outX > 160 || discard > 7 || warmup > 12 ||
            objectStall > 10 || windowLine > 144 || (pending & ~3) || vbk > 1 || opri > 1 ||
            (bcps & 0x40) || (ocps & 0x40)) return false;
        if (currentMode == 3 && (outX == 160 || line >= 144)) return false;
        for (unsigned i = 0; i < selectedCount; ++i) if (selected[i] >= 40) return false;
        return true;
    }

    template<class Archive> void state(Archive& ar) {
        ar(pixels, vram, oam, bgPal, objPal, selected, objectFetched, objectLine,
           fifo, sourceX, fifoHead, fifoSize, fetchClock, tileAttr, tileLo, tileHi,
           tileAddr, outX, discard, warmup, objectStall, lastSpriteTile,
           cgb, lcdc, statMask, scy, scx, lyc, bgp, obp0, obp1, wy, wx, vbk, bcps,
           ocps, opri, currentMode, dot, line, selectedCount, pending, statLine,
           windowYTriggered, windowActive, windowLine, frames, coincidence, startupLine, hblankStart);
    }

private:
    // FIFO entries contain color index (bits 0-1), CGB palette (bits 2-4),
    // and tile priority (bit 5). Object pixels also keep OAM index and X.
    std::array<std::uint8_t, 0x4000> vram{};
    std::array<std::uint8_t, 0xa0> oam{};
    std::array<std::uint8_t, 64> bgPal{}, objPal{};
    std::array<std::uint8_t, 10> selected{}, objectFetched{};
    std::array<std::uint32_t, 160> objectLine{};
    std::array<std::uint8_t, 16> fifo{};
    std::uint16_t sourceX{};
    std::uint8_t fifoHead{}, fifoSize{}, fetchClock{}, tileAttr{}, tileLo{}, tileHi{};
    std::uint16_t tileAddr{};
    std::uint8_t outX{}, discard{}, warmup{}, objectStall{};
    std::int16_t lastSpriteTile{-1000};
    bool cgb{};
    std::uint8_t lcdc{0x91}, statMask{}, scy{}, scx{}, lyc{}, bgp{0xfc}, obp0{0xff}, obp1{0xff};
    std::uint8_t wy{}, wx{}, vbk{}, bcps{}, ocps{}, opri{};
    std::uint8_t currentMode{2};
    std::uint16_t dot{}, hblankStart{};
    std::uint8_t line{}, selectedCount{}, pending{};
    bool statLine{}, windowYTriggered{}, windowActive{}, coincidence{true}, startupLine{};
    std::uint8_t windowLine{};
    std::uint64_t frames{};

    bool lcdOn() const { return (lcdc & 0x80) != 0; }
    std::uint8_t ly() const { return line == 153 && dot >= 4 ? 0 : line; }
    bool oamBlocked() const { return mode() >= 2; }
    int statReadMode() const {
        // CPU-visible status changes just after the scan/transfer and transfer/HBlank edges;
        // the internal transition still governs line production, DMA, and IRQ scheduling.
        if (mode() == 3 && dot == 80 && !startupLine) return 2;
        if (mode() == 0 && dot == hblankStart && dot) return 3;
        return mode();
    }
    void refreshStat() {
        const auto modeBit = currentMode == 0 ? 8 : currentMode == 1 ? 16 : currentMode == 2 ? 32 : 0;
        // The comparator stops while LCD is off; STAT retains its last comparison result.
        if (lcdOn()) coincidence = ly() == lyc;
        const bool visibleModeIrq = lcdOn() && ((statMask & modeBit) ||
             (!cgb && line == 144 && dot < 4 && (statMask & 32)));
        const bool next = visibleModeIrq || ((statMask & 64) && coincidence);
        if (next && !statLine) pending |= 2;
        statLine = next;
    }
    std::size_t vramIndex(std::uint16_t address) const {
        return static_cast<std::size_t>((address - 0x8000) + vbk * 0x2000);
    }
    void writePalette(std::array<std::uint8_t, 64>& palette, std::uint8_t& index, std::uint8_t value) {
        if (mode() != 3) palette[index & 63] = value;
        if (index & 0x80) index = static_cast<std::uint8_t>(0x80 | ((index + 1) & 63));
    }
    static std::uint32_t dmgColor(unsigned i) {
        constexpr std::array<std::uint32_t,4> levels{0xffffffffu, 0xffaaaaaau, 0xff555555u, 0xff000000u};
        return levels[i & 3];
    }
    static std::uint32_t rgbColor(const std::array<std::uint8_t,64>& data, unsigned i) {
        const unsigned color = data[i*2] | (unsigned(data[i*2+1]) << 8);
        const auto scale = [](unsigned x) { x &= 31; return (x << 3) | (x >> 2); };
        return 0xff000000u | (scale(color) << 16) | (scale(color >> 5) << 8) | scale(color >> 10);
    }

    void scanObject(std::uint8_t index) {
        if (selectedCount == selected.size()) return;
        const int row = int(line) + 16 - oam[4 * index];
        if (row >= 0 && row < ((lcdc & 4) ? 16 : 8)) selected[selectedCount++] = index;
    }

    void beginTransfer() {
        currentMode = 3;
        outX = 0;
        sourceX = scx & 0xf8;
        discard = scx & 7;
        warmup = 12;
        fifoHead = fifoSize = fetchClock = objectStall = 0;
        lastSpriteTile = -1000;
        objectFetched.fill(0);
        objectLine.fill(0);
        refreshStat();
    }

    void fetchDot() {
        // Tile number, low plane and high plane are sampled on separate dots.
        // FIFO backpressure delays the next fetch until at least 8 slots are free.
        if (!fetchClock && fifoSize > 8) return;
        ++fetchClock;
        if (fetchClock == 2) {
            const unsigned y = windowActive ? windowLine : (line + scy) & 0xff;
            const unsigned map = (lcdc & (windowActive ? 0x40 : 0x08)) ? 0x1c00 : 0x1800;
            const unsigned entry = map + ((y >> 3) & 31) * 32 + ((sourceX >> 3) & 31);
            const auto tile = vram[entry];
            tileAttr = cgb ? vram[0x2000 + entry] : 0;
            const unsigned row = (y & 7) ^ ((tileAttr & 0x40) ? 7 : 0);
            const unsigned bank = tileAttr & 8 ? 0x2000 : 0;
            const int signedTile = tile < 128 ? tile : int(tile) - 256;
            tileAddr = static_cast<std::uint16_t>(bank + row * 2 +
                     ((lcdc & 0x10) ? int(tile) * 16 : 0x1000 + signedTile * 16));
        } else if (fetchClock == 4) {
            tileLo = vram[tileAddr];
        } else if (fetchClock == 6) {
            tileHi = vram[tileAddr + 1];
            for (unsigned i = 0; i < 8; ++i) {
                const unsigned bit = tileAttr & 0x20 ? i : 7 - i;
                const auto color = static_cast<std::uint8_t>(((tileLo >> bit) & 1) | (((tileHi >> bit) & 1) << 1));
                fifo[(fifoHead + fifoSize) & 15] = static_cast<std::uint8_t>(
                    color | ((tileAttr & 7) << 2) | ((tileAttr & 0x80) >> 2));
                ++fifoSize;
            }
            sourceX += 8;
        } else if (fetchClock == 8) {
            fetchClock = 0;
        }
    }

    void fetchObject(std::uint8_t index) {
        const unsigned base = 4 * index;
        const unsigned xpos = oam[base + 1];
        const int left = int(xpos) - 8;
        const unsigned attrs = oam[base + 3];
        const int height = (lcdc & 4) ? 16 : 8;
        int row = int(line) + 16 - oam[base];
        if (row < 0 || row >= height) return;
        if (attrs & 0x40) row = height - 1 - row;
        const unsigned tile = height == 16 ? oam[base + 2] & 0xfe : oam[base + 2];
        const unsigned source = (cgb && (attrs & 8) ? 0x2000 : 0) + tile * 16 + unsigned(row) * 2;
        const auto lo = vram[source], hi = vram[source + 1];
        for (int i = 0; i < 8; ++i) {
            const int x = left + i;
            if (x < 0 || x >= 160) continue;
            const unsigned bit = attrs & 0x20 ? unsigned(i) : unsigned(7 - i);
            const unsigned color = ((lo >> bit) & 1) | (((hi >> bit) & 1) << 1);
            if (!color) continue;
            const std::uint32_t old = objectLine[std::size_t(x)];
            const auto oldIndex = (old >> 8) & 0xff, oldX = (old >> 16) & 0xff;
            const bool byX = !cgb || opri;
            if (old && (byX ? (oldX < xpos || (oldX == xpos && oldIndex < index))
                            : (oldIndex < index))) continue;
            const unsigned palette = cgb ? attrs & 7 : (attrs >> 4) & 1;
            objectLine[std::size_t(x)] = (xpos << 16) | (std::uint32_t(index) << 8) |
                                       (palette << 2) | ((attrs & 0x80) >> 2) | color;
        }
    }

    bool beginObject() {
        if (!(lcdc & 2)) return false;
        int candidate = -1;
        unsigned minX = 256;
        for (unsigned i = 0; i < selectedCount; ++i) {
            if (objectFetched[i]) continue;
            const unsigned x = oam[4 * selected[i] + 1];
            if (x <= unsigned(outX) + 8 && x < minX) {
                minX = x;
                candidate = static_cast<int>(i);
            }
        }
        if (candidate == -1) return false;
        const auto slot = static_cast<unsigned>(candidate);
        objectFetched[slot] = 1;
        fetchObject(selected[slot]);
        const int windowStart = int(wx) - 7;
        const int effectiveX = int(minX) - 8 + (windowActive ? -windowStart : int(scx));
        const int tile = (effectiveX >= 0 ? effectiveX : effectiveX - 7) / 8;
        const int phase = effectiveX & 7;
        const int extra = tile == lastSpriteTile || phase >= 5 ? 0 : 5 - phase;
        objectStall = static_cast<std::uint8_t>((minX == 0 ? 11 : 6 + extra) - 1);
        lastSpriteTile = static_cast<std::int16_t>(tile);
        return true;
    }

    void transferDot() {
        if (objectStall) { --objectStall; return; }
        if (warmup) { fetchDot(); --warmup; return; }
        const int windowStart = int(wx) - 7;
        if (!windowActive && windowYTriggered && (lcdc & 0x20) &&
            (cgb || (lcdc & 1)) && wx <= 166 && int(outX) >= windowStart && !discard) {
            windowActive = true;
            fifoHead = fifoSize = fetchClock = 0;
            sourceX = 0;
            discard = static_cast<std::uint8_t>(windowStart < 0 ? -windowStart : 0);
            warmup = 5; // The current dot is the first of six window-fetch dots.
            fetchDot();
            return;
        }
        if (!discard && beginObject()) return;
        fetchDot();
        if (!fifoSize) return;
        const auto bg = fifo[fifoHead];
        fifoHead = (fifoHead + 1) & 15;
        --fifoSize;
        if (discard) { --discard; return; }
        const auto object = objectLine[outX];
        const unsigned bgIndex = !cgb && !(lcdc & 1) ? 0 : bg & 3;
        const bool hideObject = bgIndex && (!cgb ? (object & 32) != 0 :
                                ((lcdc & 1) && ((bg | object) & 32)));
        std::uint32_t color;
        if ((lcdc & 2) && object && !hideObject) {
            const unsigned value = object & 3;
            const unsigned palette = (object >> 2) & 7;
            color = cgb ? rgbColor(objPal, palette * 4 + value)
                        : dmgColor(((palette ? obp1 : obp0) >> (value * 2)) & 3);
        } else {
            color = cgb ? rgbColor(bgPal, ((bg >> 2) & 7) * 4 + bgIndex)
                        : ((lcdc & 1) ? dmgColor((bgp >> (bgIndex * 2)) & 3) : dmgColor(0));
        }
        pixels[std::size_t(line) * 160 + outX] = color;
        if (++outX == 160) {
            currentMode = 0;
            hblankStart = dot;
            refreshStat();
        }
    }
};
}
