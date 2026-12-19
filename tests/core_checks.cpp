#include <gb/emulator.hpp>
#include "cpu_checks.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>
namespace {
std::vector<std::uint8_t> rom(bool cgb,std::initializer_list<std::uint8_t> code) {
    std::vector<std::uint8_t> out(32768);
    out[0x100]=0xc3;out[0x101]=0x50;out[0x102]=0x01;
    out[0x143]=cgb?0x80:0;out[0x147]=0;out[0x148]=0;out[0x149]=0;
    std::copy(code.begin(),code.end(),out.begin()+0x150);
    return out;
}
TEST(SM83, LocalInstructionAndBusChecks){EXPECT_NO_THROW(gb::checks::cpuChecks());}
TEST(Core, BootsAndOutputsSerial) {
    gb::Emulator e;std::string err;
    auto b=rom(false,{0x3e,0x4b,0xe0,0x01,0x3e,0x81,0xe0,0x02,0x18,0xfe});
    ASSERT_TRUE(e.loadRom(b,err))<<err;
    e.runFrame();
    EXPECT_EQ(e.serialOutput(),"K");
    EXPECT_EQ(e.registers().a,0x81);
    EXPECT_EQ(e.peek(0xff01),0xff);
    EXPECT_EQ(e.peek(0xff0f)&8,8);
}
TEST(Core, SelectsButtonsAndSetsJoypadInterrupt) {
    gb::Emulator e;std::string err;
    ASSERT_TRUE(e.loadRom(rom(false,{0x3e,0x10,0xe0,0x00,0x18,0xfe}),err))<<err;
    for(int i=0;i<3;++i)e.stepInstruction();
    EXPECT_EQ(e.peek(0xff00)&0x0f,0x0f);
    e.setButton(gb::Button::A,true);EXPECT_EQ(e.peek(0xff00)&15,14);
    EXPECT_EQ(e.peek(0xff0f)&16,16);
    e.setButton(gb::Button::A,false);EXPECT_EQ(e.peek(0xff00)&15,15);
}
TEST(Core, MachineCyclesAndDoubleSpeed) {
    gb::Emulator e;std::string err;
    ASSERT_TRUE(e.loadRom(rom(true,{0x3e,0x01,0xe0,0x4d,0x10,0x00,0x00,0x18,0xfe}),err))<<err;
    e.stepInstruction(); // JP
    EXPECT_EQ(e.clockDots(),16u);
    e.stepInstruction();e.stepInstruction();e.stepInstruction();
    ASSERT_NE(e.peek(0xff4d)&0x80,0);
    const auto dots=e.clockDots();
    e.stepInstruction();EXPECT_EQ(e.clockDots()-dots,2u);
}
TEST(Core, SnapshotReplay300Frames) {
    gb::Emulator a,b;std::string err;
    auto game=rom(true,{0x3e,0xf0,0xe0,0x12,0x3e,0x87,0xe0,0x14,0x3e,0x11,0xe0,0x25,0x3e,0x77,0xe0,0x24,0x18,0xfe});
    ASSERT_TRUE(a.loadRom(game,err))<<err;
    ASSERT_TRUE(b.loadRom(game,err))<<err;
    a.runFrame();a.runFrame();a.stepInstruction();
    const auto original=a.saveState();
    ASSERT_TRUE(b.loadState(original,err))<<err;
    EXPECT_EQ(b.saveState(),original);
    std::array<std::int16_t,4096> x{},y{};
    for(int i=0;i<300;++i) {
        a.setButton(gb::Button::A,i%7==0);b.setButton(gb::Button::A,i%7==0);
        a.runFrame();b.runFrame();
        const auto nx=a.readAudio(x),ny=b.readAudio(y);
        ASSERT_EQ(nx,ny);
        ASSERT_TRUE(std::equal(x.begin(),x.begin()+static_cast<std::ptrdiff_t>(nx),y.begin()));
        ASSERT_EQ(a.framebuffer(),b.framebuffer());
    }
    EXPECT_EQ(a.saveState(),b.saveState());
}
TEST(Core, RejectsDamagedAndWrongRomWithoutChangingSession) {
    gb::Emulator a,b;std::string err;
    ASSERT_TRUE(a.loadRom(rom(false,{0x18,0xfe}),err))<<err;
    ASSERT_TRUE(b.loadRom(rom(true,{0x18,0xfe}),err))<<err;
    a.runFrame();
    const auto before=a.saveState();
    auto invalid=before;
    invalid[100]^=1;
    EXPECT_FALSE(a.loadState(invalid,err));
    EXPECT_EQ(a.saveState(),before);
    EXPECT_FALSE(a.loadState(b.saveState(),err));
    EXPECT_EQ(a.saveState(),before);
    EXPECT_FALSE(a.loadState(std::span(invalid).first(10),err));
    EXPECT_EQ(a.saveState(),before);
}
TEST(Core, RejectsTruncatedRom) {
    gb::Emulator a;std::string err;const std::vector<std::uint8_t> bytes(100);
    EXPECT_FALSE(a.loadRom(bytes,err)); EXPECT_FALSE(err.empty());EXPECT_FALSE(a.loaded());
}
}
