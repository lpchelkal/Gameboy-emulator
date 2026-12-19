#include "gb/cartridge.hpp"
#include <cstdlib>
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::abort(); } } while (false)

std::vector<uint8_t> makeRom(unsigned sizeCode,uint8_t type,uint8_t ram=0,bool color=false) {
    std::vector<uint8_t> result((std::size_t{32768} << sizeCode));
    for(unsigned i=0;i<result.size()/16384;++i) {
        result[i*16384]=static_cast<uint8_t>(i);
        result[i*16384+1]=static_cast<uint8_t>(i>>8);
    }
    result[0x143]=color ? 0x80 : 0;
    result[0x147]=type;
    result[0x148]=static_cast<uint8_t>(sizeCode);
    result[0x149]=ram;
    return result;
}
int main() {
    gb::Cartridge c;
    std::string err;
    auto r=makeRom(0,0x09,2);
    CHECK(c.load(r,err) && !c.color() && c.hasBattery());
    c.write(0xA000,9); CHECK(c.read(0xA000)==9);
    auto b=c.battery(); CHECK(b.size()==8192 && b[0]==9);
    c.write(0xA000,7);CHECK(c.restoreBattery(b)&&c.read(0xA000)==9);
    CHECK(!c.load(std::span<const uint8_t>(r).first(256),err) && c.read(0xA000)==9);
    r=makeRom(5,3,3,true); CHECK(c.load(r,err) && c.color());
    CHECK(c.read(0x4000)==1);
    c.write(0x4000,1);c.write(0x2000,0); CHECK(c.read(0x4000)==33 && c.read(0)==0);
    c.write(0x6000,1); CHECK(c.read(0)==32);
    c.write(0,10); c.write(0xA001,12); c.write(0x4000,0); CHECK(c.read(0xA001)==255);
    c.write(0x4000,1);CHECK(c.read(0xA001)==12);
    // A multicart header at the next 256 KiB boundary changes the wiring.
    const std::array<uint8_t,4> logoPrefix{0xCE,0xED,0x66,0x66};
    for (const std::size_t offset : {0u,0x40000u}) {
        std::copy(logoPrefix.begin(),logoPrefix.end(),r.begin()+static_cast<std::ptrdiff_t>(offset+0x104));
        uint8_t checksum=0;
        for (std::size_t i=0x134;i<=0x14C;++i)
            checksum=static_cast<uint8_t>(checksum-r[offset+i]-1);
        r[offset+0x14D]=checksum;
    }
    CHECK(c.load(r,err));
    c.write(0x4000,1);c.write(0x2000,0);
    CHECK(c.read(0x4000)==17 && c.read(0)==0);
    c.write(0x2000,16);CHECK(c.read(0x4000)==16);
    c.write(0x6000,1);CHECK(c.read(0)==16);
    r=makeRom(3,6);CHECK(c.load(r,err));
    c.write(0x2100,7);CHECK(c.read(0x4000)==7);
    c.write(0x0000,0x0A);c.write(0xA222,0xAB);CHECK(c.read(0xA022)==0xFB);
    b=c.battery();CHECK(b.size()==512);
    r=makeRom(8,0x1E,4);CHECK(c.load(r,err));
    c.write(0x2000,0);c.write(0x3000,1);CHECK(c.read(0x4000)==0&&c.read(0x4001)==1);
    c.write(0x3000,0);CHECK(c.read(0x4000)==0&&c.read(0x4001)==0);
    c.write(0,10);c.write(0x4000,0x0E);c.write(0xA111,33);c.write(0x4000,6);CHECK(c.read(0xA111)==33);
    r=makeRom(1,0x10,3); CHECK(c.load(r,err));
    c.write(0,10);c.write(0x4000,8);c.write(0xA000,59);
    c.write(0x6000,0);c.write(0x6000,1);
    for(unsigned i=0;i<4194304;++i)c.tick();
    CHECK(c.read(0xA000)==59);
    c.write(0x6000,0);c.write(0x6000,1);
    CHECK(c.read(0xA000)==0);
    c.write(0x4000,9);CHECK(c.read(0xA000)==1);
    c.write(0x4000,0x0C);c.write(0xA000,0x40);
    c.write(0x4000,8);c.write(0xA000,5);
    for(unsigned i=0;i<4194304;++i)c.tick();
    c.write(0x6000,0);c.write(0x6000,1);CHECK(c.read(0xA000)==5);
    b=c.battery(); CHECK(c.load(r,err)&&c.restoreBattery(b));
    c.write(0,10);c.write(0x4000,8);CHECK(c.read(0xA000)==5);
    b.back()=255;CHECK(!c.restoreBattery(b));CHECK(c.read(0xA000)==5);
    c.advanceRtc(20);
    CHECK(c.read(0xA000)==5); // Halted clock does not advance on host catch-up.
    c.write(0x4000,0x0C);c.write(0xA000,0x01);
    c.write(0x4000,0x0B);c.write(0xA000,255); // Day 511.
    c.advanceRtc(86400);
    c.write(0x6000,0);c.write(0x6000,1);
    CHECK(c.read(0xA000)==0);
    c.write(0x4000,0x0C);CHECK(c.read(0xA000)==0x80);
    CHECK(c.validState());
    std::puts("Cartridge mapper, battery and deterministic RTC checks passed.");
}
