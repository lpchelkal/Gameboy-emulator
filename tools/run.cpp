#include <gb/emulator.hpp>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>
namespace {
unsigned number(std::string_view s) {
    unsigned v{};
    auto [p,e]=std::from_chars(s.data(),s.data()+s.size(),v);
    if(e!=std::errc{}||p!=s.data()+s.size())throw std::runtime_error("Invalid count");
    return v;
}
void dumpPpm(const std::filesystem::path& path, const gb::Emulator::Pixels& pixels) {
    std::ofstream out(path,std::ios::binary);
    out<<"P6\n160 144\n255\n";
    for(auto rgba:pixels) {
        const char rgb[]{static_cast<char>(rgba>>16),static_cast<char>(rgba>>8),static_cast<char>(rgba)};
        out.write(rgb,3);
    }
    out.close();
    if(!out)throw std::runtime_error("Cannot write framebuffer");
}
}
int main(int argc,char** argv) {
    if(argc<2 || std::string_view(argv[1])=="--help") {
        std::cout<<"Usage: gb-run ROM [--frames N | --steps N] [--trace] [--ppm FILE] [--expect TEXT] [--mooneye]\n";
        return argc<2?2:0;
    }
    try {
        unsigned frames=120,steps=0;
        bool stepMode=false,trace=false,mooneye=false; std::string ppm,expect;
        for(int i=2;i<argc;++i) {
            const std::string_view arg=argv[i];
            auto take=[&]() -> std::string_view { if(++i>=argc)throw std::runtime_error("Missing option value"); return argv[i]; };
            if(arg=="--frames"){frames=number(take());stepMode=false;}
            else if(arg=="--steps"){steps=number(take());stepMode=true;}
            else if(arg=="--trace")trace=true;
            else if(arg=="--ppm")ppm=take();
            else if(arg=="--expect")expect=take();
            else if(arg=="--mooneye")mooneye=true;
            else throw std::runtime_error("Unknown option: "+std::string(arg));
        }
        gb::Emulator core; std::string error;
        std::ifstream input(argv[1],std::ios::binary|std::ios::ate);
        const auto size=input?input.tellg():std::streampos(-1);
        if(size<0 || size>std::streampos(16*1024*1024)) throw std::runtime_error("Cannot open ROM or invalid file length");
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        input.seekg(0);
        if(!input.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(bytes.size())))
            throw std::runtime_error("Cannot read ROM");
        if(!core.loadRom(bytes,error))throw std::runtime_error(error);
        const auto count=stepMode?steps:frames;
        auto signature=[&]{const auto r=core.registers();return r.b==3&&r.c==5&&r.d==8&&r.e==13&&r.h==21&&r.l==34;};
        for(unsigned i=0;i<count;++i) {
            if(trace) {
                const auto r=core.registers();
                std::cerr<<std::hex<<std::setfill('0')<<"PC="<<std::setw(4)<<r.pc<<" SP="<<std::setw(4)<<r.sp
                         <<" AF="<<std::setw(2)<<unsigned(r.a)<<std::setw(2)<<unsigned(r.f)
                         <<" OP="<<std::setw(2)<<unsigned(core.peek(r.pc))<<'\n';
            }
            if(stepMode)core.stepInstruction(); else core.runFrame();
            if(mooneye && signature())break;
        }
        if(!ppm.empty())dumpPpm(ppm,core.framebuffer());
        const auto serial=core.serialOutput();
        std::cout<<serial;
        if(!expect.empty() && serial.find(expect)==std::string::npos) {std::cerr<<"Expected serial output not seen\n";return 1;}
        if(mooneye) {
            if(!signature()) {std::cerr<<"Mooneye pass signature not seen\n";return 1;}
            std::cerr<<"Mooneye pass signature found\n";
        }
    } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 2;}
}
