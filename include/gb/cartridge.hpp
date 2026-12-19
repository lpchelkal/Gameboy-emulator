#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace gb {

class Cartridge {
public:
    bool load(std::span<const uint8_t> image, std::string& error) {
        constexpr std::array<std::size_t, 6> ramSizes{0, 2048, 8192, 32768, 131072, 65536};
        if (image.size() < 0x150) {
            error = "Truncated cartridge header";
            return false;
        }
        const auto kind = image[0x147];
        auto mapper = Mapper::None;
        bool ram = false, battery = false, rtc = false, rumble = false;
        switch (kind) {
        case 0x00: break;
        case 0x08: ram = true; break;
        case 0x09: ram = battery = true; break;
        case 0x01: mapper = Mapper::Mbc1; break;
        case 0x02: mapper = Mapper::Mbc1; ram = true; break;
        case 0x03: mapper = Mapper::Mbc1; ram = battery = true; break;
        case 0x05: mapper = Mapper::Mbc2; ram = true; break;
        case 0x06: mapper = Mapper::Mbc2; ram = battery = true; break;
        case 0x0F: mapper = Mapper::Mbc3; rtc = battery = true; break;
        case 0x10: mapper = Mapper::Mbc3; ram = rtc = battery = true; break;
        case 0x11: mapper = Mapper::Mbc3; break;
        case 0x12: mapper = Mapper::Mbc3; ram = true; break;
        case 0x13: mapper = Mapper::Mbc3; ram = battery = true; break;
        case 0x19: mapper = Mapper::Mbc5; break;
        case 0x1A: mapper = Mapper::Mbc5; ram = true; break;
        case 0x1B: mapper = Mapper::Mbc5; ram = battery = true; break;
        case 0x1C: mapper = Mapper::Mbc5; rumble = true; break;
        case 0x1D: mapper = Mapper::Mbc5; ram = rumble = true; break;
        case 0x1E: mapper = Mapper::Mbc5; ram = battery = rumble = true; break;
        default: {
            constexpr char digits[] = "0123456789ABCDEF";
            error = std::string("Unsupported cartridge type 0x") + digits[kind >> 4] + digits[kind & 15];
            return false;
        }
        }
        std::size_t romBanks = 0;
        const auto size = image[0x148];
        if (size <= 8) romBanks = std::size_t{2} << size;
        else if (size >= 0x52 && size <= 0x54) romBanks = 64 + (std::size_t{8} << (size - 0x52));
        else {
            error = "Invalid cartridge ROM size code";
            return false;
        }
        if (image.size() < romBanks * BankSize) {
            error = "ROM is shorter than its cartridge header declares";
            return false;
        }
        if (image.size() % BankSize != 0 || image.size() > 512 * BankSize) {
            error = "ROM length must be a whole number of 16 KiB banks (maximum 8 MiB)";
            return false;
        }
        // Some ROM dumps have extra banks or padding; only declared banks are visible.
        std::size_t ramBytes = 0;
        if (mapper == Mapper::Mbc2) ramBytes = 512;
        else if (ram) {
            if (image[0x149] >= ramSizes.size()) {
                error = "Invalid cartridge RAM size code";
                return false;
            }
            ramBytes = ramSizes[image[0x149]];
        }
        const auto count = romBanks * BankSize;
        std::vector<uint8_t> newRom(image.begin(), image.begin() + static_cast<std::ptrdiff_t>(count));
        std::vector<uint8_t> newRam(ramBytes, mapper == Mapper::Mbc2 ? 0x0F : 0xFF);
        const bool cgb = (image[0x143] & 0x80) != 0;
        std::string newTitle;
        const std::size_t titleEnd = cgb ? 0x13F : 0x144;
        for (std::size_t i = 0x134; i < titleEnd && image[i] != 0; ++i) {
            const auto v = image[i];
            newTitle.push_back(v >= 0x20 && v < 0x7F ? static_cast<char>(v) : '?');
        }

        rom_ = std::move(newRom); ram_ = std::move(newRam); title_ = std::move(newTitle);
        mapper_ = mapper; romBanks_ = romBanks; ramBytes_ = ramBytes;
        multicart_ = mapper == Mapper::Mbc1 && romBanks == 64 && isMulticart(image);
        cgb_ = cgb; hasBattery_ = battery; hasRtc_ = rtc; hasRumble_ = rumble;
        rtc_.fill(0); latched_.fill(0); rtcDots_ = 0; hasLatched_ = false;
        reset();
        error.clear();
        return true;
    }

    bool color() const { return cgb_; }
    bool hasBattery() const { return hasBattery_; }
    const std::string& title() const { return title_; }
    void reset() {
        lowBank_ = 1; highBank_ = 0; selected_ = 0; mode_ = false;
        ramEnabled_ = mapper_ == Mapper::None;
        latchArmed_ = false;
        hasLatched_ = false;
    }

    uint8_t read(uint16_t addr) const {
        if (addr < 0x8000) {
            if (rom_.empty() || romBanks_ == 0) return 0xFF;
            const auto bank = romBank(addr >= 0x4000) % romBanks_;
            return rom_[bank * BankSize + (addr & 0x3FFF)];
        }
        if (addr < 0xA000 || addr >= 0xC000 || !ramEnabled_) return 0xFF;
        if (mapper_ == Mapper::Mbc3 && selected_ >= 0x08 && selected_ <= 0x0C)
            return hasRtc_ ? (hasLatched_ ? latched_ : rtc_)[selected_ - 0x08] : 0xFF;
        const auto offset = ramAddress(addr);
        if (offset >= ram_.size()) return 0xFF;
        return mapper_ == Mapper::Mbc2 ? static_cast<uint8_t>(0xF0 | ram_[offset]) : ram_[offset];
    }

    void write(uint16_t addr, uint8_t val) {
        if (addr < 0x8000) {
            switch (mapper_) {
            case Mapper::None: return;
            case Mapper::Mbc1:
                if (addr < 0x2000) ramEnabled_ = enabled(val);
                else if (addr < 0x4000) lowBank_ = nonzero(val & 31);
                else if (addr < 0x6000) highBank_ = val & 3;
                else mode_ = (val & 1) != 0;
                return;
            case Mapper::Mbc2:
                if (addr < 0x4000) {
                    if (addr & 0x0100) lowBank_ = nonzero(val & 15);
                    else ramEnabled_ = enabled(val);
                }
                return;
            case Mapper::Mbc3:
                if (addr < 0x2000) ramEnabled_ = enabled(val);
                else if (addr < 0x4000) lowBank_ = nonzero(val & 127);
                else if (addr < 0x6000) selected_ = val;
                else {
                    if (hasRtc_ && latchArmed_ && val == 1) {
                        latched_ = rtc_;
                        hasLatched_ = true;
                    }
                    latchArmed_ = val == 0;
                }
                return;
            case Mapper::Mbc5:
                if (addr < 0x2000) ramEnabled_ = enabled(val);
                else if (addr < 0x3000) lowBank_ = val;
                else if (addr < 0x4000) highBank_ = val & 1;
                else if (addr < 0x6000) selected_ = val & (hasRumble_ ? 7 : 15);
                return;
            }
        }
        if (addr < 0xA000 || addr >= 0xC000 || !ramEnabled_) return;
        if (mapper_ == Mapper::Mbc3 && selected_ >= 0x08 && selected_ <= 0x0C) {
            if (hasRtc_) {
                const auto index = static_cast<std::size_t>(selected_ - 0x08);
                constexpr uint8_t masks[]{63, 63, 31, 255, 0xC1};
                rtc_[index] = val & masks[index];
                if (index == 0) rtcDots_ = 0;
            }
            return;
        }
        const auto index = ramAddress(addr);
        if (index < ram_.size())
            ram_[index] = mapper_ == Mapper::Mbc2 ? static_cast<uint8_t>(val & 15) : val;
    }

    void tick() {
        if (hasRtc_ && (rtc_[4] & 0x40) == 0 && ++rtcDots_ >= ClockRate) {
            rtcDots_ = 0;
            incrementSecond();
        }
    }

    // Optional host-supplied wall-time catch-up after loading battery data.
    // Normal emulation and state restoration do not consult the host clock.
    void advanceRtc(uint64_t elapsedSeconds) {
        if (!hasRtc_ || (rtc_[4] & 0x40) != 0 || elapsedSeconds == 0) return;
        constexpr uint64_t Day = 86400;
        constexpr uint64_t Period = 512 * Day;
        const uint64_t currentDays = rtc_[3] + ((rtc_[4] & 1u) << 8);
        const uint64_t current = currentDays * Day + rtc_[2] * 3600u + rtc_[1] * 60u + rtc_[0];
        auto next = current + elapsedSeconds % Period;
        if (elapsedSeconds >= Period || next >= Period) rtc_[4] |= 0x80;
        next %= Period;
        const auto day = next / Day;
        rtc_[4] = static_cast<uint8_t>((rtc_[4] & 0xC0) | (day >> 8));
        rtc_[3] = static_cast<uint8_t>(day);
        const auto withinDay = next % Day;
        rtc_[2] = static_cast<uint8_t>(withinDay / 3600);
        rtc_[1] = static_cast<uint8_t>(withinDay / 60 % 60);
        rtc_[0] = static_cast<uint8_t>(withinDay % 60);
    }

    std::vector<uint8_t> battery() const {
        if (!hasBattery_) return {};
        auto bytes = ram_;
        if (hasRtc_) {
            bytes.insert(bytes.end(), {'G','B','R','T',1});
            bytes.insert(bytes.end(), rtc_.begin(), rtc_.end());
            for (unsigned shift = 0; shift < 32; shift += 8)
                bytes.push_back(static_cast<uint8_t>(rtcDots_ >> shift));
        }
        return bytes;
    }

    bool restoreBattery(std::span<const uint8_t> data) {
        if (!hasBattery_) return data.empty();
        const auto size = ramBytes_ + (hasRtc_ ? 14 : 0);
        if (data.size() != size) return false;
        std::array<uint8_t, 5> nextRtc{};
        uint32_t nextDots = 0;
        if (hasRtc_) {
            const auto trailer = data.subspan(ramBytes_);
            if (trailer[0] != 'G' || trailer[1] != 'B' || trailer[2] != 'R' || trailer[3] != 'T' ||
                trailer[4] != 1) return false;
            std::copy_n(trailer.begin()+5, nextRtc.size(), nextRtc.begin());
            for (unsigned i = 0; i < 4; ++i)
                nextDots |= uint32_t{trailer[10+i]} << (i*8);
            if (!validRtc(nextRtc) || nextDots >= ClockRate) return false;
        }
        ram_ = std::vector<uint8_t>(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(ramBytes_));
        if (mapper_ == Mapper::Mbc2)
            for (auto& cell : ram_) cell &= 15;
        if (hasRtc_) {
            rtc_ = nextRtc;
            rtcDots_ = nextDots;
            hasLatched_ = false;
        }
        return true;
    }

    template<class Archive> void state(Archive& ar) {
        ar(ram_, lowBank_, highBank_, selected_, mode_, ramEnabled_,
           rtc_, latched_, rtcDots_, hasLatched_, latchArmed_);
    }

    bool validState() const {
        return ram_.size() == ramBytes_ && rtcDots_ < ClockRate &&
               validRtc(rtc_) && validRtc(latched_);
    }

private:
    enum class Mapper : uint8_t { None, Mbc1, Mbc2, Mbc3, Mbc5 };
    static constexpr std::size_t BankSize = 16384;
    static constexpr uint32_t ClockRate = 4194304;
    Mapper mapper_ = Mapper::None;
    std::vector<uint8_t> rom_;
    std::vector<uint8_t> ram_;
    std::string title_;
    std::size_t romBanks_ = 0;
    std::size_t ramBytes_ = 0;
    bool multicart_ = false;
    bool cgb_ = false, hasBattery_ = false, hasRtc_ = false, hasRumble_ = false;
    bool mode_ = false, ramEnabled_ = true, hasLatched_ = false, latchArmed_ = false;
    uint8_t lowBank_ = 1, highBank_ = 0, selected_ = 0;
    std::array<uint8_t, 5> rtc_{}, latched_{};
    uint32_t rtcDots_ = 0;

    static bool isMulticart(std::span<const uint8_t> image) {
        constexpr std::array<uint8_t, 4> LogoPrefix{0xCE, 0xED, 0x66, 0x66};
        if (!std::equal(LogoPrefix.begin(), LogoPrefix.end(), image.begin() + 0x104))
            return false;
        // A 1 MiB MBC1 multicart uses four independent 256 KiB banks of banks.
        // Look for a matching logo in a valid sub-ROM header; don't mistake normal
        // bank-aligned data, all-zero filler, or the primary header for a subgame.
        for (std::size_t offset = 0x40000; offset < 0x100000; offset += 0x40000) {
            uint8_t checksum = 0;
            for (std::size_t i = 0x134; i <= 0x14C; ++i)
                checksum = static_cast<uint8_t>(checksum - image[offset + i] - 1);
            if (checksum == image[offset + 0x14D] &&
                std::equal(image.begin() + 0x104, image.begin() + 0x134,
                           image.begin() + static_cast<std::ptrdiff_t>(offset + 0x104)))
                return true;
        }
        return false;
    }

    static bool enabled(uint8_t val) { return (val & 15) == 0x0A; }
    static uint8_t nonzero(uint8_t val) { return val ? val : 1; }
    static bool validRtc(const std::array<uint8_t, 5>& x) {
        return x[0] <= 63 && x[1] <= 63 && x[2] <= 31 && (x[4] & 0x3E) == 0;
    }
    std::size_t romBank(bool high) const {
        if (!high) return mapper_ == Mapper::Mbc1 && mode_ ? ((highBank_ & 3u) << (multicart_ ? 4 : 5)) : 0;
        if (mapper_ == Mapper::None) return 1;
        if (mapper_ == Mapper::Mbc1) {
            const auto registerValue = nonzero(lowBank_ & 31);
            if (multicart_) return ((highBank_ & 3u) << 4) | (registerValue & 15u);
            return ((highBank_ & 3u) << 5) | registerValue;
        }
        if (mapper_ == Mapper::Mbc2) return nonzero(lowBank_ & 15);
        if (mapper_ == Mapper::Mbc3) return nonzero(lowBank_ & 127);
        return (std::size_t{highBank_ & 1u} << 8) | lowBank_;
    }
    std::size_t ramAddress(uint16_t addr) const {
        if (ram_.empty()) return ram_.size();
        const std::size_t within = addr - 0xA000;
        if (mapper_ == Mapper::Mbc2) return within & 511;
        std::size_t bank = 0;
        if (mapper_ == Mapper::Mbc1 && mode_) bank = highBank_ & 3;
        else if (mapper_ == Mapper::Mbc3) {
            if (selected_ >= 4) return ram_.size();
            bank = selected_;
        } else if (mapper_ == Mapper::Mbc5) bank = selected_ & (hasRumble_ ? 7 : 15);
        return (bank * 8192 + within) % ram_.size();
    }
    void incrementSecond() {
        if (++rtc_[0] < 60) return;
        rtc_[0] = 0;
        if (++rtc_[1] < 60) return;
        rtc_[1] = 0;
        if (++rtc_[2] < 24) return;
        rtc_[2] = 0;
        if (++rtc_[3] != 0) return;
        if (rtc_[4] & 1) rtc_[4] = static_cast<uint8_t>((rtc_[4] & 0x40) | 0x80);
        else rtc_[4] |= 1;
    }
};
}
