#include "gb/apu.hpp"
#include <cassert>
#include <algorithm>
#include <array>
int main() {
    gb::Apu a;
    a.reset(true);
    assert(a.read(0xff26)==0xf1);
    a.write(0xff26,0);
    assert(a.read(0xff26)==0x70);
    a.write(0xff16,0x3f); // ignored while off on CGB
    a.write(0xff26,0x80);
    a.write(0xff16,0xff); // duty 3 and length 1
    a.write(0xff17,0xf0);
    a.write(0xff18,0); a.write(0xff19,0xc0);
    assert(a.read(0xff26)&2);
    a.frameSequencerTick();
    assert(!(a.read(0xff26)&2));
    a.write(0xff19,0x80); // retrigger w/o length
    a.write(0xff24,0x77); a.write(0xff25,0x20);
    std::array<std::int16_t,960> out{};
    unsigned count=0;
    bool audible=false;
    for(int k=0;k<100;k++) {
        for(int i=0;i<(k<4?41944:41943);i++) a.tick();
        auto n=a.readAudio(out); count+=n;
        for(unsigned i=1;i<n;i+=2) assert(out[i]==0);
        for(unsigned i=0;i<n;i+=2) audible=audible||out[i]!=0;
    }
    assert(count==96000);
    assert(audible);
    assert(a.validState());
    a.write(0xff23,0x80); assert(!(a.read(0xff26)&8));
    a.write(0xff21,0xf0); a.write(0xff23,0x80); assert(a.read(0xff26)&8);
    a.write(0xff21,0); assert(!(a.read(0xff26)&8));
    a.write(0xff1a,0x80); a.write(0xff1c,0x20); a.write(0xff1e,0x80);
    assert(a.read(0xff26)&4);
    a.write(0xff1a,0); assert(!(a.read(0xff26)&4));
    // CH1 overflow immediately disables the swept square when triggered.
    a.write(0xff10,0x11); // addition, pace 1, shift 1
    a.write(0xff12,0xf0);
    a.write(0xff13,0x00); a.write(0xff14,0x86); // 1536 + 768 > 2047
    assert(!(a.read(0xff26)&1));
    gb::Apu dmg;
    dmg.reset(false);
    assert(dmg.read(0xff76)==0xff && dmg.read(0xff77)==0xff);
    dmg.write(0xff26,0);
    dmg.write(0xff16,0x3f); // length load works off on DMG
    dmg.write(0xff26,0x80);
    dmg.write(0xff17,0xf0); dmg.write(0xff19,0xc0);
    assert(dmg.read(0xff26)&2);
    dmg.frameSequencerTick();
    assert(!(dmg.read(0xff26)&2));
    for(unsigned i=0;i<1000000;i++) a.tick();
    assert(a.droppedSamples()>0);
    assert(a.validState());
}
