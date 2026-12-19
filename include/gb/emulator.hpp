#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace gb {
enum class Button : std::uint8_t { Right, Left, Up, Down, A, B, Select, Start };
struct Registers {
    std::uint8_t a{},f{},b{},c{},d{},e{},h{},l{};
    std::uint16_t sp{},pc{};
    bool ime{},halted{};
};
class Emulator {
public:
    using Pixels = std::array<std::uint32_t,160*144>;
    Emulator();
    ~Emulator();
    Emulator(Emulator&&) noexcept;
    Emulator& operator=(Emulator&&) noexcept;
    Emulator(const Emulator&) = delete;
    Emulator& operator=(const Emulator&) = delete;
    bool loadRom(std::span<const std::uint8_t> bytes, std::string& error);
    bool loadRomFile(const std::filesystem::path&, std::string& error);
    void reset();
    bool loaded() const;
    bool color() const;
    void stepInstruction();
    void runFrame();
    std::uint64_t clockDots() const;
    std::uint64_t frameCount() const;
    void setButton(Button, bool);
    const Pixels& framebuffer() const;
    std::size_t readAudio(std::span<std::int16_t>);
    std::uint16_t pc() const;
    Registers registers() const;
    std::uint8_t peek(std::uint16_t) const;
    std::string serialOutput() const;
    // Optional real Unix seconds for cartridge RTC. When unset, use emulated time.
    void realtimeRtc(bool enable);
    std::vector<std::uint8_t> saveState() const;
    bool loadState(std::span<const std::uint8_t>, std::string& error);
    bool flushBattery(std::string& error);
    std::filesystem::path dataDirectory() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
