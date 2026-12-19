#include <gb/emulator.hpp>
#include <gb/apu.hpp>
#include <gb/cartridge.hpp>
#include <gb/cpu.hpp>
#include <gb/ppu.hpp>
#include "archive.hpp"
#include "digest.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <utility>
namespace gb {
namespace {
using detail::Bytes;
constexpr std::uint64_t dotsPerSecond=4'194'304;
constexpr std::uint64_t dotsPerFrame=70'224;
constexpr std::array<std::uint8_t,8> stateMagic{'G','B','C','S','T','A','T','E'};
constexpr std::uint32_t stateVersion=1;
constexpr std::array<std::uint8_t,8> batteryMagic{'G','B','C','B','A','T','T','1'};
constexpr std::size_t maxSerial=65536;
std::filesystem::path dataBase() {
    if (const char* path=std::getenv("GB_EMULATOR_DATA"); path && *path) return path;
    if (const char* home=std::getenv("HOME"); home && *home) {
#ifdef __APPLE__
        return std::filesystem::path(home)/"Library"/"Application Support"/"GameBoyColor";
#else
        if (const char* xdg=std::getenv("XDG_DATA_HOME"); xdg && *xdg)
            return std::filesystem::path(xdg)/"gameboy-color";
        return std::filesystem::path(home)/".local"/"share"/"gameboy-color";
#endif
    }
    return std::filesystem::temp_directory_path()/"gameboy-color";
}
Bytes fileRead(const std::filesystem::path& path) {
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    if(!f) throw std::runtime_error("Cannot open "+path.string());
    const auto n=f.tellg();
    if(n<0 || static_cast<std::uint64_t>(n)>detail::fileLimit) throw std::runtime_error("Invalid file length");
    Bytes out(static_cast<std::size_t>(n));
    f.seekg(0);
    if(n && !f.read(reinterpret_cast<char*>(out.data()),n)) throw std::runtime_error("Read failed");
    return out;
}
void atomicStore(const std::filesystem::path& path,std::span<const std::uint8_t> data) {
    std::filesystem::create_directories(path.parent_path());
    const auto temp=std::filesystem::path(path.string()+".tmp");
    {
        std::ofstream f(temp,std::ios::binary|std::ios::trunc);
        if(!f || (data.size() && !f.write(reinterpret_cast<const char*>(data.data()),static_cast<std::streamsize>(data.size()))))
            throw std::runtime_error("Could not write "+temp.string());
        f.close();
        if(!f) throw std::runtime_error("Could not close "+temp.string());
    }
    if(std::filesystem::exists(path))
        std::filesystem::copy_file(path,std::filesystem::path(path.string()+".bak"),
                                   std::filesystem::copy_options::overwrite_existing);
    std::filesystem::rename(temp,path);
}
std::int64_t unixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
}

struct Emulator::Impl {
    Cpu cpu;
    Cartridge cart;
    Ppu ppu;
    Apu apu;
    std::array<std::uint8_t,0x8000> wram{};
    std::array<std::uint8_t,0x7f> hram{};
    std::uint16_t div{};
    std::uint8_t tima{},tma{},tac{},reloadDelay{};
    bool reloaded{};
    std::uint8_t ie{},flags{},wramBank{1},joySelect{0x30},keys{};
    bool wake{},ds{},key1{},dotPhase{};
    std::uint8_t sb{},sc{},serialBits{},sentSerial{};
    std::uint16_t serialCycles{};
    Bytes serial;
    std::uint8_t oamSrc{},oamTransferSrc{},oamIndex{},oamDelay{},oamPhase{};
    bool oamActive{};
    std::uint16_t hdmaSrc{},hdmaDst{0x8000};
    std::uint8_t hdmaBlocks{},hdmaBytes{},hdmaPhase{};
    bool hdmaActive{},hdmaHblank{};
    std::array<std::uint8_t,4> extra{};
    std::uint64_t dots{};
    detail::Digest romHash{};
    bool isLoaded{},isColor{},onDisk{},wallRtc{};
    std::filesystem::path directory;
    Bytes lastBattery;
    std::uint64_t batteryDue{5*dotsPerSecond};
    std::string batteryError;
    bool protectBattery{};

    void reset() {
        cpu.reset(isColor); cart.reset(); ppu.reset(isColor); apu.reset(isColor);
        wram.fill(0); hram.fill(0); extra.fill(0);
        // Post-boot entry state without supplying a proprietary boot ROM.
        div=isColor?0x267c:0xabcc; tima=tma=tac=reloadDelay=0; reloaded=false;
        ie=0; flags=1; wramBank=1; keys=0; joySelect=0x30;
        wake=ds=key1=dotPhase=false;
        sb=sc=serialBits=sentSerial=0; serialCycles=0; serial.clear();
        oamSrc=oamTransferSrc=0xff; oamIndex=oamDelay=oamPhase=0; oamActive=false;
        hdmaSrc=0; hdmaDst=0x8000; hdmaBlocks=hdmaBytes=hdmaPhase=0; hdmaActive=hdmaHblank=false;
        dots=0; batteryDue=5*dotsPerSecond;
    }
    bool timerInput() const {
        constexpr std::array<unsigned,4> bit{9,3,5,7};
        return (tac&4u) && ((div>>bit[tac&3u])&1u);
    }
    bool audioInput() const { return (div>>(ds?13:12))&1u; }
    void incrementTimer() {
        if(reloadDelay || reloaded) return;
        ++tima;
        if(!tima) reloadDelay=4;
    }
    void setDiv(std::uint16_t value) {
        const auto before=timerInput(), audioBefore=audioInput();
        div=value;
        if(before && !timerInput()) incrementTimer();
        if(audioBefore && !audioInput()) apu.frameSequencerTick();
    }
    std::uint8_t joy() const {
        std::uint8_t bits=0x0f;
        if(!(joySelect&0x10)) bits&=static_cast<std::uint8_t>(~keys)&15;
        if(!(joySelect&0x20)) bits&=static_cast<std::uint8_t>(~(keys>>4))&15;
        return static_cast<std::uint8_t>(0xc0|joySelect|bits);
    }
    void joyChanged(std::uint8_t old) {
        if ((old&static_cast<std::uint8_t>(~joy())&15)!=0) { flags|=0x10; wake=true; }
    }
    void serialTick() {
        if((sc&0x81)!=0x81 || !serialBits) return;
        const unsigned period=(isColor && (sc&2))?16:512;
        if(++serialCycles<period) return;
        serialCycles=0; sb=static_cast<std::uint8_t>((sb<<1)|1);
        if(--serialBits) return;
        sc&=0x7f; flags|=8;
        if(serial.size()<maxSerial) serial.push_back(sentSerial);
    }
    static bool ppuReg(std::uint16_t a) {
        return (a>=0xff40 && a<=0xff45) || (a>=0xff47 && a<=0xff4b) || a==0xff4f || (a>=0xff68 && a<=0xff6c);
    }
    static bool audioReg(std::uint16_t a) { return (a>=0xff10 && a<=0xff3f) || a==0xff76 || a==0xff77; }
    std::size_t wramOffset(std::uint16_t a) const {
        if(a>=0xe000) a=static_cast<std::uint16_t>(a-0x2000);
        if(a<0xd000) return a-0xc000;
        return 0x1000*static_cast<std::size_t>(wramBank)+(a-0xd000);
    }
    std::uint8_t read(std::uint16_t a) const {
        if(a<0x8000 || (a>=0xa000 && a<0xc000)) return cart.read(a);
        if(a<0xa000) return ppu.read(a);
        if(a<0xfe00) return wram[wramOffset(a)];
        if(a<0xfea0) return ppu.read(a);
        if(a<0xff00) return 0xff;
        if(a>=0xff80 && a<0xffff) return hram[a-0xff80];
        if(ppuReg(a)) return ppu.read(a);
        if(audioReg(a)) return apu.read(a);
        switch(a) {
        case 0xff00:return joy();
        case 0xff01:return sb;
        case 0xff02:return sc|(isColor?0x7c:0x7e);
        case 0xff04:return static_cast<std::uint8_t>(div>>8);
        case 0xff05:return tima;
        case 0xff06:return tma;
        case 0xff07:return tac|0xf8;
        case 0xff0f:return flags|0xe0;
        case 0xff46:return oamSrc;
        case 0xff4d:return isColor?static_cast<std::uint8_t>(0x7e|(ds?0x80:0)|(key1?1:0)):0xff;
        case 0xff55:return isColor?static_cast<std::uint8_t>((hdmaActive?0:0x80)|((hdmaBlocks-1)&0x7f)):0xff;
        case 0xff70:return isColor?static_cast<std::uint8_t>(0xf8|wramBank):0xff;
        case 0xff72:case 0xff73:case 0xff74:return isColor?extra[a-0xff72]:0xff;
        case 0xff75:return isColor?static_cast<std::uint8_t>(0x8f|extra[3]):0xff;
        case 0xffff:return ie;
        default:return 0xff;
        }
    }
    void write(std::uint16_t a,std::uint8_t v) {
        if(a<0x8000 || (a>=0xa000 && a<0xc000)) { cart.write(a,v); return; }
        if(a<0xa000 || (a>=0xfe00 && a<0xfea0) || ppuReg(a)) { ppu.write(a,v); return; }
        if(a<0xfe00) { wram[wramOffset(a)]=v; return; }
        if(a>=0xff80 && a<0xffff) { hram[a-0xff80]=v; return; }
        if(audioReg(a)) { apu.write(a,v); return; }
        switch(a) {
        case 0xff00:{ const auto old=joy(); joySelect=v&0x30; joyChanged(old); break; }
        case 0xff01:sb=v; break;
        case 0xff02:sc=v&(isColor?0x83:0x81); serialBits=(sc&0x80)?8:0; serialCycles=0; sentSerial=sb; break;
        case 0xff04:setDiv(0); break;
        case 0xff05:if(!reloaded) { tima=v; reloadDelay=0; } break;
        case 0xff06:tma=v; if(reloaded)tima=v; break;
        case 0xff07:{const auto before=timerInput(); tac=v&7; if(before && !timerInput()) incrementTimer(); break;}
        case 0xff0f:flags=v&0x1f; break;
        case 0xff46:oamSrc=v; oamDelay=8; break;
        case 0xff4d:if(isColor) key1=v&1; break;
        case 0xff51:if(isColor&&!hdmaActive) hdmaSrc=static_cast<std::uint16_t>((v<<8)|(hdmaSrc&0xf0)); break;
        case 0xff52:if(isColor&&!hdmaActive) hdmaSrc=static_cast<std::uint16_t>((hdmaSrc&0xff00)|(v&0xf0)); break;
        case 0xff53:if(isColor&&!hdmaActive) hdmaDst=static_cast<std::uint16_t>(0x8000|((v&0x1f)<<8)|(hdmaDst&0xf0)); break;
        case 0xff54:if(isColor&&!hdmaActive) hdmaDst=static_cast<std::uint16_t>((hdmaDst&0xff00)|(v&0xf0)); break;
        case 0xff55:
            if(!isColor) break;
            if(hdmaActive) { if(hdmaHblank && !(v&0x80)){ hdmaActive=false; hdmaBytes=0; } break; }
            hdmaBlocks=static_cast<std::uint8_t>((v&0x7f)+1);
            hdmaHblank=(v&0x80) && (ppu.read(0xff40)&0x80);
            hdmaActive=true; hdmaPhase=0;
            hdmaBytes=(!hdmaHblank || ppu.mode()==0)?16:0;
            break;
        case 0xff70:if(isColor){wramBank=v&7;if(!wramBank)wramBank=1;} break;
        case 0xff72:case 0xff73:case 0xff74:if(isColor)extra[a-0xff72]=v; break;
        case 0xff75:if(isColor)extra[3]=v&0x70; break;
        case 0xffff:ie=v; break;
        default:break;
        }
    }
    void oamTick() {
        // FF46 starts a new DMA two M cycles after the store. A previous
        // transfer keeps owning its bus until the replacement starts.
        bool copyNow=false;
        if(oamDelay && --oamDelay==0) {
            oamTransferSrc=oamSrc;
            oamIndex=oamPhase=0;
            oamActive=true;
            copyNow=true;
        }
        if(!oamActive) return;
        // The last byte still owns the bus during its transfer cycle.
        if(oamIndex==160) { oamActive=false; return; }
        if(!copyNow && ++oamPhase<4) return;
        oamPhase=0;
        auto src=static_cast<std::uint16_t>((oamTransferSrc<<8)|oamIndex);
        if(src>=0xe000) src=static_cast<std::uint16_t>(src-0x2000);
        ppu.dmaOam(oamIndex++,read(src));
    }
    int busDomain(std::uint16_t a) const {
        if(a>=0x8000 && a<0xa000) return 1;
        if(isColor && a>=0xc000 && a<0xfe00) return 2;
        return 0;
    }
    bool oamBlocks(std::uint16_t a) const {
        if(!oamActive || a>=0xff80 || a==0xff46) return false;
        if(a>=0xfe00 && a<0xfea0) return true;
        auto src=static_cast<std::uint16_t>(oamTransferSrc<<8);
        if(src>=0xe000) src=static_cast<std::uint16_t>(src-0x2000);
        return a<0xfe00 && busDomain(a)==busDomain(src);
    }
    void dmaTick(int oldPpuMode) {
        if(!hdmaActive) return;
        if(hdmaHblank && oldPpuMode!=0 && ppu.mode()==0 && (ppu.read(0xff40)&0x80)) {
            hdmaBytes=16; hdmaPhase=0;
        }
        if( !hdmaBytes && hdmaHblank && !(ppu.read(0xff40)&0x80)) { hdmaHblank=false; hdmaBytes=16; hdmaPhase=0; }
        if(!hdmaBytes || ++hdmaPhase<2) return;
        hdmaPhase=0;
        const auto src=hdmaSrc++;
        const auto val=(src>=0x8000 && src<0xa000) || src>=0xe000 ? std::uint8_t{0xff}:read(src);
        ppu.dmaVram(hdmaDst,val);
        hdmaDst=static_cast<std::uint16_t>(0x8000|((hdmaDst+1)&0x1fff));
        if(--hdmaBytes==0) {
            if(--hdmaBlocks==0) hdmaActive=false;
            else if(!hdmaHblank) hdmaBytes=16;
        }
    }
    void tickT() {
        reloaded=false;
        if(reloadDelay && --reloadDelay==0) { tima=tma; flags|=4; reloaded=true; }
        setDiv(static_cast<std::uint16_t>(div+1));
        serialTick(); oamTick();
        if(ds) { dotPhase=!dotPhase; if(dotPhase) return; }
        const auto oldMode=ppu.mode();
        ppu.tick(); apu.tick(); cart.tick(); ++dots;
        flags|=ppu.takeInterrupts();
        dmaTick(oldMode);
    }
    void cpuIdle() { for(unsigned i=0;i<4;++i) tickT(); }
    void finishDma() { while(hdmaActive && hdmaBytes) cpuIdle(); }
    std::uint8_t cpuRead(std::uint16_t a) {
        finishDma(); cpuIdle(); return oamBlocks(a)?0xff:read(a);
    }
    void cpuWrite(std::uint16_t a,std::uint8_t v) {
        finishDma(); cpuIdle(); if(!oamBlocks(a)) write(a,v); flags|=ppu.takeInterrupts();
    }
    std::uint8_t pendingInterrupts() const {return static_cast<std::uint8_t>(ie&flags&0x1f);}
    void acknowledgeInterrupt(std::uint8_t bit) { flags&=static_cast<std::uint8_t>(~(1u<<bit));}
    bool stopWake() {return std::exchange(wake,false);}
    bool switchSpeed() {
        if(!isColor||!key1) return false;
        setDiv(0);
        key1=false; ds=!ds; dotPhase=false; return true;
    }
    template<class Archive> void state(Archive& ar) {
        cpu.state(ar); cart.state(ar); ppu.state(ar); apu.state(ar);
        ar(wram,hram,div,tima,tma,tac,reloadDelay,reloaded,ie,flags,wramBank,joySelect,keys,wake,ds,key1,
           dotPhase,sb,sc,serialBits,sentSerial,serialCycles,serial,oamSrc,oamTransferSrc,oamIndex,oamDelay,oamPhase,oamActive,
           hdmaSrc,hdmaDst,hdmaBlocks,hdmaBytes,hdmaPhase,hdmaActive,hdmaHblank,extra,dots);
    }
    bool valid() const {
        return wramBank>=1 && wramBank<=7 && tac<=7 && reloadDelay<=4 && flags<=31 && serialBits<=8 &&
               serialCycles<=512 && serial.size()<=maxSerial && oamIndex<=160 &&
               oamPhase<4 && oamDelay<=8 && hdmaBlocks<=128 && hdmaBytes<=16 && hdmaPhase<2 &&
               (!hdmaActive||hdmaBlocks>0) && hdmaDst>=0x8000 && hdmaDst<=0x9fff &&
               dots < (std::uint64_t{1}<<62) && cart.validState() && apu.validState() && ppu.validState();
    }
};

Emulator::Emulator():p(std::make_unique<Impl>()) {}
Emulator::~Emulator() { if(p){try{std::string ignored;flushBattery(ignored);}catch(...){}} }
Emulator::Emulator(Emulator&&) noexcept=default;
Emulator& Emulator::operator=(Emulator&& rhs) noexcept {
    if(this!=&rhs) { if(p){try{std::string ignored;flushBattery(ignored);}catch(...){}} p=std::move(rhs.p); }
    return *this;
}
bool Emulator::loadRom(std::span<const std::uint8_t> bytes,std::string& err) {
    try {
        err.clear();
        auto next=std::make_unique<Impl>();
        if(!next->cart.load(bytes,err)) return false;
        next->romHash=detail::digest(bytes); next->isLoaded=true; next->isColor=next->cart.color();
        next->directory=dataBase()/detail::toHex(next->romHash); next->wallRtc=p->wallRtc;
        next->reset();
        if(!flushBattery(err)) return false;
        p=std::move(next); return true;
    } catch(const std::exception& e){err=e.what();return false;}
}
bool Emulator::loadRomFile(const std::filesystem::path& path,std::string& err) {
    try {
        if(!loadRom(fileRead(path),err)) return false;
        p->onDisk=true;
        const auto save=p->directory/"cartridge.sav";
        auto restore=[&](const std::filesystem::path& pathToRead) {
            const auto bytes=fileRead(pathToRead);
            if(bytes.size()<16 || !std::equal(batteryMagic.begin(),batteryMagic.end(),bytes.begin())) return false;
            detail::Reader reader{std::span<const std::uint8_t>(bytes).subspan(8)};
            std::int64_t savedAt{}; reader(savedAt);
            if(!p->cart.restoreBattery(reader.data.subspan(reader.pos))) return false;
            p->lastBattery=p->cart.battery();
            // Emulator snapshots use only simulated time. Desktop cartridge
            // saves optionally account for time while the application was off.
            const auto now=unixSeconds();
            if(p->wallRtc && savedAt>0 && now>savedAt)
                p->cart.advanceRtc(static_cast<std::uint64_t>(now-savedAt));
            return true;
        };
        if(std::filesystem::exists(save)) {
            bool ok=false;
            try { ok=restore(save); } catch(...) {}
            if(!ok) {
                try { ok=restore(save.string()+".bak"); } catch(...) {}
                if(!ok) {
                    p->protectBattery=true;
                    p->batteryError="Could not read cartridge.sav or backup; originals were left untouched.";
                }
            }
        }
        if(!p->batteryError.empty()) err=p->batteryError;
        return true;
    } catch(const std::exception& e){err=e.what();return false;}
}
void Emulator::reset() { if(loaded())p->reset(); }
bool Emulator::loaded() const { return p && p->isLoaded; }
bool Emulator::color() const { return p->isColor; }
void Emulator::stepInstruction() {
    if(!loaded())return;
    if(p->hdmaActive && p->hdmaBytes) p->finishDma();
    p->cpu.step(*p);
    if(p->onDisk && p->dots>=p->batteryDue) {
        p->batteryDue=p->dots+5*dotsPerSecond;
        std::string ignored;
        if(!flushBattery(ignored))p->batteryError=ignored;
    }
}
void Emulator::runFrame() {
    if(!loaded())return;
    const auto target=p->dots+dotsPerFrame;
    const auto frame=p->ppu.frameCount();
    do { stepInstruction(); }while(p->dots<target && frame==p->ppu.frameCount());
}
std::uint64_t Emulator::clockDots() const {return p->dots;}
std::uint64_t Emulator::frameCount() const {return p->ppu.frameCount();}
void Emulator::setButton(Button button,bool pressed) {
    const auto ind=static_cast<unsigned>(button);
    if(ind>=8)return;
    const auto old=p->joy();
    const auto mask=static_cast<std::uint8_t>(1u<<ind);
    if(pressed){ if(!(p->keys&mask)) p->wake=true; p->keys|=mask; }
    else p->keys &= static_cast<std::uint8_t>(~mask);
    p->joyChanged(old);
}
const Emulator::Pixels& Emulator::framebuffer() const{return p->ppu.pixels;}
std::size_t Emulator::readAudio(std::span<std::int16_t> out){return p->apu.readAudio(out);}
std::uint16_t Emulator::pc() const{return p->cpu.pc;}
Registers Emulator::registers() const {
    const auto& c=p->cpu;
    return {c.a,c.f,c.b,c.c,c.d,c.e,c.h,c.l,c.sp,c.pc,c.ime,c.halted};
}
std::uint8_t Emulator::peek(std::uint16_t address) const {return p->read(address);}
std::string Emulator::serialOutput() const{return {p->serial.begin(),p->serial.end()};}
void Emulator::realtimeRtc(bool enable){p->wallRtc=enable;}
std::vector<std::uint8_t> Emulator::saveState() const {
    if(!loaded())return {};
    detail::Writer w; w(stateMagic,stateVersion,p->romHash);
    p->state(w);
    const auto sum=detail::digest(w.out); w(sum);
    return std::move(w.out);
}
bool Emulator::loadState(std::span<const std::uint8_t> bytes,std::string& err) {
    try {
        err.clear();
        if(!loaded())throw std::runtime_error("Load the ROM before restoring a snapshot");
        if(bytes.size()<76 || bytes.size()>detail::fileLimit) throw std::runtime_error("Invalid snapshot length");
        const auto body=bytes.first(bytes.size()-32);
        const auto sum=detail::digest(body);
        if(!std::equal(sum.begin(),sum.end(),bytes.end()-32))throw std::runtime_error("Snapshot integrity check failed");
        detail::Reader r{body}; decltype(stateMagic) const& expected=stateMagic;
        std::array<std::uint8_t,8> magic{}; std::uint32_t version{}; detail::Digest hash{};
        r(magic,version,hash);
        if(magic!=expected || version!=stateVersion)throw std::runtime_error("Unsupported snapshot version");
        if(hash!=p->romHash)throw std::runtime_error("Snapshot belongs to another ROM");
        auto next=std::make_unique<Impl>(*p);
        next->state(r);
        if(r.pos!=body.size() || !next->valid())throw std::runtime_error("Invalid snapshot data");
        next->batteryDue=next->dots+5*dotsPerSecond;
        p=std::move(next); return true;
    }catch(const std::exception& e){err=e.what();return false;}
}
bool Emulator::flushBattery(std::string& err) {
    try {
        err.clear();
        if(!p || !p->onDisk) return true;
        if(p->protectBattery)throw std::runtime_error(p->batteryError);
        const auto bytes=p->cart.battery();
        if(bytes.empty() || bytes==p->lastBattery)return true;
        detail::Writer w; w(batteryMagic,unixSeconds());
        w.out.insert(w.out.end(),bytes.begin(),bytes.end());
        atomicStore(p->directory/"cartridge.sav",w.out);
        p->lastBattery=bytes;
        return true;
    } catch(const std::exception& e){err=e.what();return false;}
}
std::filesystem::path Emulator::dataDirectory() const{return p->directory;}
}
