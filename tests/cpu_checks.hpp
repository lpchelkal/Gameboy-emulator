#pragma once
#include "gb/cpu.hpp"
#include <array>
#include <stdexcept>
#include <vector>

namespace gb::checks {
inline void cpuChecks() {
    struct FlatBus {
        struct Access {
            char kind;
            std::uint16_t address{};
            std::uint8_t value{};
            bool operator==(const Access&) const = default;
        };
        std::array<std::uint8_t,65536> mem{};
        std::vector<Access> trace;
        std::uint8_t pending{};
        bool speedPrepared{}, woke{};
        std::uint8_t cpuRead(std::uint16_t address) {
            trace.push_back({'r',address,mem[address]});
            return mem[address];
        }
        void cpuWrite(std::uint16_t address, std::uint8_t value) {
            trace.push_back({'w',address,value});
            mem[address]=value;
        }
        void cpuIdle() { trace.push_back({'i'}); }
        std::uint8_t pendingInterrupts() const { return pending; }
        void acknowledgeInterrupt(std::uint8_t index) {
            pending = static_cast<std::uint8_t>(pending & ~(1u << index));
        }
        bool switchSpeed() const { return speedPrepared; }
        bool stopWake() const { return woke; }
    };
    const auto require = [](bool ok,const char* msg) { if (!ok) throw std::runtime_error(msg); };
    Cpu cpu;
    FlatBus bus;
    auto clear = [&] { cpu.reset(false); bus=FlatBus{}; };

    clear();
    bus.mem[0x100]=0x20; // JR NZ, signed displacement
    bus.mem[0x101]=0xfe;
    cpu.step(bus);
    require(cpu.pc==0x102 && bus.trace.size()==2,"CPU untaken JR NZ");
    cpu.pc=0x100;
    cpu.f=0;
    bus.trace.clear();
    cpu.step(bus);
    require(cpu.pc==0x100 && bus.trace.size()==3,"CPU taken negative JR");

    clear();
    cpu.h=0xc0; cpu.l=0x20; cpu.f=0x10;
    bus.mem[0x100]=0xcb;
    bus.mem[0x101]=0x46; // BIT 0,(HL), no write on a BIT instruction
    bus.mem[0xc020]=0xfe;
    cpu.step(bus);
    require(cpu.f==0xb0 && bus.trace==std::vector<FlatBus::Access>{
        {'r',0x100,0xcb},{'r',0x101,0x46},{'r',0xc020,0xfe}}, "CPU CB BIT bus trace");

    clear();
    bus.mem[0x100]=0x76; // HALT bug: the next opcode fetch suppresses PC increment
    bus.mem[0x101]=0x3e;
    bus.mem[0x102]=0x10;
    bus.pending=1;
    cpu.step(bus);
    require(!cpu.halted && cpu.pc==0x101,"CPU HALT bug not armed");
    cpu.step(bus);
    require(cpu.a==0x3e && cpu.pc==0x102,"CPU HALT duplicated fetch");

    clear();
    bus.mem[0x100]=0xfb; // EI
    bus.mem[0x101]=0x00; // NOP
    bus.pending=0x14;
    cpu.step(bus);
    require(!cpu.ime && cpu.pc==0x101,"CPU EI enabled immediately");
    cpu.step(bus);
    require(cpu.ime && cpu.pc==0x102,"CPU EI did not enable after next opcode");
    bus.trace.clear();
    cpu.step(bus);
    require(!cpu.ime && cpu.pc==0x50 && bus.pending==0x10 && cpu.sp==0xfffc,
            "CPU interrupt priority, IME or vector");
    require(bus.trace==std::vector<FlatBus::Access>{
         {'i'},{'i'},{'w',0xfffd,0x01},{'w',0xfffc,0x02},{'i'}},
        "CPU interrupt entry trace");

    clear();
    bus.mem[0x100]=0xfb; bus.mem[0x101]=0xf3;
    bus.pending=1;
    cpu.step(bus); cpu.step(bus);
    require(!cpu.ime && cpu.pc==0x102,"CPU DI did not cancel delayed EI");

    clear();
    bus.mem[0x100]=0x10; bus.mem[0x101]=0;
    cpu.step(bus);
    require(cpu.stopped && cpu.pc==0x102 && bus.trace.size()==1,"CPU STOP entry");
    cpu.step(bus);
    require(cpu.stopped && cpu.pc==0x102,"CPU advanced during STOP");
    bus.woke=true;
    cpu.step(bus);
    require(!cpu.stopped && cpu.pc==0x103,"CPU did not wake from STOP");

    clear();
    bus.mem[0x100]=0x10;
    bus.speedPrepared=true;
    cpu.step(bus);
    require(!cpu.stopped && cpu.pc==0x102,"CPU prepared speed switch entered STOP");

    clear();
    bus.mem[0x100]=0xd3;
    cpu.step(bus); cpu.step(bus);
    require(cpu.isLocked() && cpu.pc==0x101 && bus.trace.back().kind=='i',"CPU invalid opcode lock");
}
}
