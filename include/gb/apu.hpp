#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gb {

// DMG/CGB four-channel sound hardware. The bus supplies falling DIV-APU
// edges independently from the base-clock dots used by the oscillators.
class Apu {
    struct Square {
        bool on{}, envelopeActive{}, lengthOn{}, clocked{}, advanced{};
        std::uint8_t duty{}, phase{}, level{}, envelopeClock{};
        std::uint16_t frequency{}, timer{}, length{};
        template<class A> void state(A& a) {
            a(on, envelopeActive, lengthOn, clocked, advanced, duty, phase, level, envelopeClock,
              frequency, timer, length);
        }
    };
    struct Wave {
        bool on{}, lengthOn{};
        std::uint8_t pos{}, sample{}, accessWindow{};
        std::uint16_t frequency{}, timer{}, length{};
        template<class A> void state(A& a) {
            a(on, lengthOn, pos, sample, accessWindow, frequency, timer, length);
        }
    };
    struct Noise {
        bool on{}, envelopeActive{}, lengthOn{};
        std::uint8_t level{}, envelopeClock{};
        std::uint16_t length{}, lfsr{};
        std::uint32_t timer{};
        template<class A> void state(A& a) {
            a(on, envelopeActive, lengthOn, level, envelopeClock, length, lfsr, timer);
        }
    };
    static constexpr std::array<std::uint8_t, 0x17> readMask{
        0x80,0x3f,0x00,0xff,0xbf,0xff,
        0x3f,0x00,0xff,0xbf,0x7f,0xff,0x9f,0xff,0xbf,0xff,
        0xff,0x00,0x00,0xbf,0x00,0x00,0x70
    };
    static constexpr std::array<std::uint8_t,4> patterns{0x01,0x81,0x87,0x7e};
    static constexpr std::array<std::uint8_t,8> divisors{8,16,32,48,64,80,96,112};
    static constexpr std::uint32_t dotRate=4194304, sampleRate=48000;
    static constexpr std::uint32_t queueCapacity=16384;
    std::array<std::uint8_t,0x17> regs_{};
    std::array<std::uint8_t,16> waveRam_{};
    Square s1_{},s2_{};
    Wave w_{};
    Noise n_{};
    bool cgb_{},power_{},sweepOn_{},negateUsed_{};
    std::uint8_t frameStep_{},sweepTimer_{};
    std::uint16_t sweepShadow_{};
    std::uint32_t phase_{}, writePos_{}, readPos_{}, queued_{};
    std::uint64_t drops_{};
    std::int32_t capL_{},capR_{};
    std::array<std::int16_t,queueCapacity> queue_{};

    static constexpr std::uint16_t squarePeriod(std::uint16_t f) {
        return static_cast<std::uint16_t>((2048-f)*4);
    }
    static constexpr std::uint16_t wavePeriod(std::uint16_t f) {
        return static_cast<std::uint16_t>((2048-f)*2);
    }
    std::uint32_t noisePeriod() const {
        return std::uint32_t(divisors[regs_[0x12]&7]) << (regs_[0x12]>>4);
    }
    static constexpr std::uint8_t periodOr8(std::uint8_t v) {
        return (v&7)?std::uint8_t(v&7):std::uint8_t(8);
    }
    bool nextStepClocksLength() const { return (frameStep_&1)==0; }
    template<class Ch> static void clockLength(Ch& c) {
        if(c.lengthOn && c.length && --c.length==0) c.on=false;
    }
    template<class Ch> void changeLength(Ch& c,bool enable,bool trigger,std::uint16_t max) {
        const auto extra=!nextStepClocksLength();
        if (!c.lengthOn && enable && extra && c.length && --c.length==0)
            c.on=false;
        c.lengthOn=enable;
        if(trigger && c.length==0) c.length=std::uint16_t(max-((extra&&enable)?1:0));
    }
    template<class Ch> void triggerEnv(Ch& c,std::uint8_t reg) {
        c.level=reg>>4;
        c.envelopeClock=periodOr8(reg);
        if(frameStep_==7) ++c.envelopeClock;
        c.envelopeActive=true;
        c.on=(reg&0xf8)!=0;
    }
    template<class Ch> static void clockEnv(Ch& c,std::uint8_t reg) {
        if(c.envelopeClock && --c.envelopeClock) return;
        c.envelopeClock=periodOr8(reg);
        if(!(reg&7)||!c.envelopeActive) return;
        const int next=int(c.level)+((reg&8)?1:-1);
        if(next>=0&&next<=15) c.level=std::uint8_t(next);
        else c.envelopeActive=false;
    }
    std::uint16_t sweepCalc() {
        const auto delta=sweepShadow_>>(regs_[0]&7);
        if(regs_[0]&8) { negateUsed_=true; return std::uint16_t(sweepShadow_-delta); }
        return std::uint16_t(sweepShadow_+delta);
    }
    void clockSweep() {
        if(sweepTimer_ && --sweepTimer_) return;
        const auto step=std::uint8_t(regs_[0]&7);
        const auto pace=std::uint8_t((regs_[0]>>4)&7);
        sweepTimer_=periodOr8(pace);
        if(!sweepOn_||!pace) return;
        const auto next=sweepCalc();
        if(next>2047) {s1_.on=false; return;}
        if(!step) return;
        s1_.frequency=sweepShadow_=next;
        regs_[3]=std::uint8_t(next); regs_[4]=std::uint8_t((regs_[4]&0x40)|(next>>8));
        if(sweepCalc()>2047) s1_.on=false;
    }
    void triggerSquare(Square& c,std::uint8_t env,bool sweep) {
        c.clocked=true;
        c.timer=std::uint16_t((squarePeriod(c.frequency)&~3u)|(c.timer&3u));
        triggerEnv(c,env);
        if(!sweep) return;
        sweepShadow_=c.frequency;
        const auto pace=std::uint8_t((regs_[0]>>4)&7);
        const auto step=std::uint8_t(regs_[0]&7);
        sweepTimer_=periodOr8(pace); sweepOn_=(pace||step); negateUsed_=false;
        if(step && sweepCalc()>2047) c.on=false;
    }
    static void squareTick(Square& c) {
        if(!c.clocked) return;
        if(c.timer && --c.timer) return;
        c.timer=squarePeriod(c.frequency);
        c.phase=std::uint8_t((c.phase+1)&7); c.advanced=true;
    }
    void waveTick() {
        if(w_.accessWindow) --w_.accessWindow;
        if (!w_.on) return;
        if(w_.timer && --w_.timer) return;
        w_.timer=wavePeriod(w_.frequency);
        w_.pos=std::uint8_t((w_.pos+1)&31);
        w_.sample=waveRam_[w_.pos>>1];
        w_.accessWindow=2;
    }
    void noiseTick() {
        if(n_.timer && --n_.timer) return;
        n_.timer=noisePeriod();
        if((regs_[0x12]>>4)>=14) return;
        const auto b=std::uint16_t((n_.lfsr^(n_.lfsr>>1))&1);
        n_.lfsr=std::uint16_t((n_.lfsr>>1)|(b<<14));
        if(regs_[0x12]&8) n_.lfsr=std::uint16_t((n_.lfsr&~0x40u)|(b<<6));
    }
    static std::uint8_t pulseDac(const Square& c) {
        return c.on && c.advanced && (patterns[c.duty]&(0x80u>>c.phase))? c.level:0;
    }
    std::uint8_t waveDac() const {
        const auto gain=std::uint8_t((regs_[0xc]>>5)&3);
        if(!w_.on||!gain) return 0;
        const auto x=(w_.pos&1)?w_.sample&15:w_.sample>>4;
        return std::uint8_t(x>>(gain-1));
    }
    std::uint8_t noiseDac() const {return n_.on && !(n_.lfsr&1)? n_.level:0;}
    void pushPair(std::int16_t l,std::int16_t r) {
        if(queued_==queueCapacity) {
            readPos_=(readPos_+2)%queueCapacity; queued_-=2; drops_+=2;
        }
        queue_[writePos_]=l; queue_[writePos_+1]=r;
        writePos_=(writePos_+2)%queueCapacity; queued_+=2;
    }
    std::int16_t filter(int v,std::int32_t& cap) const {
        // Fixed-point first-order HPF. Using only integer state keeps state
        // replay bit-exact across CPUs. Coefficients approximate each model.
        const auto x=v*64; // full mixer range fits comfortably in S16
        const auto e=x*128-cap;
        cap+=static_cast<std::int32_t>((std::int64_t(e)*(cgb_?5785:240))/65536);
        return static_cast<std::int16_t>(std::clamp(e/128,-32768,32767));
    }
    void sample() {
        const std::array<int,4> signal{
            (regs_[2]&0xf8)?15-2*pulseDac(s1_):0,
            (regs_[7]&0xf8)?15-2*pulseDac(s2_):0,
            (regs_[0xa]&0x80)?15-2*waveDac():0,
            (regs_[0x11]&0xf8)?15-2*noiseDac():0
        };
        int l=0,r=0;
        for(unsigned i=0;i<4;i++) {
            if(regs_[0x15]&(1u<<i)) r+=signal[i];
            if(regs_[0x15]&(0x10u<<i)) l+=signal[i];
        }
        pushPair(filter(l*(1+((regs_[0x14]>>4)&7)),capL_),filter(r*(1+(regs_[0x14]&7)),capR_));
    }
    void powerDown() {
        const auto a=s1_.length,b=s2_.length,c=w_.length,d=n_.length;
        regs_={}; s1_={}; s2_={}; w_={}; n_={};
        if(!cgb_) { s1_.length=a; s2_.length=b; w_.length=c; n_.length=d; }
        sweepOn_=negateUsed_=false; sweepShadow_=0; sweepTimer_=0;
        frameStep_=0; power_=false;
    }

public:
    void reset(bool cgb) {
        *this=Apu{};
        cgb_=cgb; power_=true;
        // Common post-boot state, without requiring original boot ROM.
        regs_[1]=0x80; regs_[2]=0xf3; regs_[0x14]=0x77; regs_[0x15]=0xf3;
        s1_.duty=2; s1_.on=true; s1_.clocked=true; s1_.advanced=true; s1_.level=15; s1_.timer=8192;
        constexpr std::array<std::uint8_t,16> cgbWave{
            0x00,0xff,0x00,0xff,0x00,0xff,0x00,0xff,
            0x00,0xff,0x00,0xff,0x00,0xff,0x00,0xff
        };
        constexpr std::array<std::uint8_t,16> dmgWave{
            0x84,0x40,0x43,0xaa,0x2d,0x78,0x92,0x3c,
            0x60,0x59,0x59,0xb0,0x34,0xb8,0x2e,0xda
        };
        waveRam_=cgb?cgbWave:dmgWave;
    }
    std::uint8_t read(std::uint16_t addr) const {
        if(addr==0xff76) return cgb_?std::uint8_t(pulseDac(s1_)|(pulseDac(s2_)<<4)):0xff;
        if(addr==0xff77) return cgb_?std::uint8_t(waveDac()|(noiseDac()<<4)):0xff;
        if(addr>=0xff30&&addr<=0xff3f) {
            if(w_.on) {
                if(!cgb_&&!w_.accessWindow) return 0xff;
                return waveRam_[w_.pos>>1];
            }
            return waveRam_[addr-0xff30];
        }
        if(addr==0xff26) return std::uint8_t(0x70 | (power_?0x80:0) |
            (n_.on?8:0)|(w_.on?4:0)|(s2_.on?2:0)|(s1_.on?1:0));
        if(addr>=0xff10&&addr<0xff26) return std::uint8_t(regs_[addr-0xff10]|readMask[addr-0xff10]);
        return 0xff;
    }
    void write(std::uint16_t addr,std::uint8_t val) {
        if(addr>=0xff30&&addr<=0xff3f) {
            if(!w_.on) waveRam_[addr-0xff30]=val;
            else if(cgb_||w_.accessWindow) waveRam_[w_.pos>>1]=val;
            return;
        }
        if(addr==0xff26) {
            if(power_&&!(val&0x80)) powerDown();
            else if(!power_&&(val&0x80)) {frameStep_=0; power_=true;}
            return;
        }
        if(addr<0xff10||addr>=0xff26) return;
        const auto i=addr-0xff10;
        if(!power_) {
            if(!cgb_) switch(i) {
                case 1: s1_.length=std::uint16_t(64-(val&63)); break;
                case 6: s2_.length=std::uint16_t(64-(val&63)); break;
                case 0xb: w_.length=std::uint16_t(256-val); break;
                case 0x10: n_.length=std::uint16_t(64-(val&63)); break;
                default: break;
            }
            return;
        }
        switch(i) {
        case 0: if(negateUsed_&&(regs_[0]&8)&&!(val&8)) s1_.on=false; break;
        case 1: s1_.duty=val>>6; s1_.length=std::uint16_t(64-(val&63)); break;
        case 2: if(!(val&0xf8)) s1_.on=false; break;
        case 3: s1_.frequency=std::uint16_t((s1_.frequency&0x700)|val); break;
        case 4:
            s1_.frequency=std::uint16_t((s1_.frequency&255)|((val&7)<<8));
            changeLength(s1_,val&0x40,val&0x80,64);
            if(val&0x80) triggerSquare(s1_,regs_[2],true);
            break;
        case 6: s2_.duty=val>>6; s2_.length=std::uint16_t(64-(val&63)); break;
        case 7: if(!(val&0xf8)) s2_.on=false; break;
        case 8: s2_.frequency=std::uint16_t((s2_.frequency&0x700)|val); break;
        case 9:
            s2_.frequency=std::uint16_t((s2_.frequency&255)|((val&7)<<8));
            changeLength(s2_,val&0x40,val&0x80,64);
            if(val&0x80) triggerSquare(s2_,regs_[7],false);
            break;
        case 0xa: if(!(val&0x80)) w_.on=false; break;
        case 0xb: w_.length=std::uint16_t(256-val); break;
        case 0xd: w_.frequency=std::uint16_t((w_.frequency&0x700)|val); break;
        case 0xe:
            w_.frequency=std::uint16_t((w_.frequency&255)|((val&7)<<8));
            changeLength(w_,val&0x40,val&0x80,256);
            if(val&0x80) {
                if(!cgb_ && w_.on && w_.timer==2) {
                    auto index=std::uint8_t(((w_.pos+1)&31)>>1);
                    if(index<4) waveRam_[0]=waveRam_[index];
                    else { index &= 12; for(unsigned j=0;j<4;j++) waveRam_[j]=waveRam_[index+j]; }
                }
                w_.on=(regs_[0xa]&0x80)!=0; w_.pos=0; w_.accessWindow=0;
                w_.timer=std::uint16_t(wavePeriod(w_.frequency)+6);
            }
            break;
        case 0x10: n_.length=std::uint16_t(64-(val&63)); break;
        case 0x11: if(!(val&0xf8)) n_.on=false; break;
        case 0x13:
            changeLength(n_,val&0x40,val&0x80,64);
            if(val&0x80) { triggerEnv(n_,regs_[0x11]); n_.lfsr=0x7fff; n_.timer=noisePeriod(); }
            break;
        default: break;
        }
        regs_[i]=val;
    }
    void frameSequencerTick() {
        if(!power_) return;
        if(!(frameStep_&1)) {clockLength(s1_);clockLength(s2_);clockLength(w_);clockLength(n_);}
        if((frameStep_&3)==2) clockSweep();
        if(frameStep_==7) {clockEnv(s1_,regs_[2]);clockEnv(s2_,regs_[7]);clockEnv(n_,regs_[0x11]);}
        frameStep_=std::uint8_t((frameStep_+1)&7);
    }
    void tick() {
        if(power_) { squareTick(s1_); squareTick(s2_); waveTick(); noiseTick(); }
        phase_+=sampleRate;
        if(phase_>=dotRate) {phase_-=dotRate; sample();}
    }
    std::size_t readAudio(std::span<std::int16_t> out) {
        const auto count=std::min<std::size_t>(out.size()&~std::size_t(1),queued_);
        for(std::size_t i=0;i<count;++i) {
            out[i]=queue_[readPos_]; queue_[readPos_]=0;
            readPos_=(readPos_+1)%queueCapacity;
        }
        queued_-=static_cast<std::uint32_t>(count);
        return count;
    }
    std::uint64_t droppedSamples() const {return drops_;}
    bool validState() const {
        const auto squareValid=[](const Square& c) {
            return c.duty<=3 && c.phase<=7 && c.level<=15 && c.envelopeClock<=9 &&
                   c.frequency<=2047 && c.timer<=8195 && c.length<=64;
        };
        return squareValid(s1_) && squareValid(s2_) && w_.pos<=31 &&
               w_.accessWindow<=2 && w_.frequency<=2047 && w_.timer<=4102 &&
               w_.length<=256 && n_.level<=15 && n_.envelopeClock<=9 &&
               n_.length<=64 && n_.lfsr<=0x7fff && n_.timer<=(112u<<15) &&
               frameStep_<=7 && sweepTimer_<=8 && sweepShadow_<=2047 &&
               phase_<dotRate && readPos_<queueCapacity && writePos_<queueCapacity &&
               queued_<=queueCapacity && ((readPos_|writePos_|queued_)&1)==0 &&
               (readPos_+queued_)%queueCapacity==writePos_ &&
               capL_>=-3932160 && capL_<=3932160 &&
               capR_>=-3932160 && capR_<=3932160;
    }
    template<class A> void state(A& a) {
        a(regs_,waveRam_,cgb_,power_,sweepOn_,negateUsed_,frameStep_,sweepTimer_,sweepShadow_,
          phase_,writePos_,readPos_,queued_,drops_,capL_,capR_,queue_);
        s1_.state(a);s2_.state(a);w_.state(a);n_.state(a);
    }
};

} // namespace gb
