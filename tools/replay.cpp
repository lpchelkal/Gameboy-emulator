#include <gb/emulator.hpp>
#include "../src/digest.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>
int main(int argc,char** argv) {
    try {
        if(argc!=4)throw std::runtime_error("Usage: gb-replay prepare START EXPECTED | verify START EXPECTED");
        const std::string_view command=argv[1];
        std::vector<std::uint8_t> rom(32768);
        std::array<std::uint8_t,16> code{0x3e,0xf0,0xe0,0x12,0x3e,0x87,0xe0,0x14,0x3e,0x11,0xe0,0x25,0x3e,0x77,0xe0,0x24};
        rom[0x100]=0xc3;rom[0x101]=0x50;rom[0x102]=0x01;rom[0x143]=0x80;
        std::copy(code.begin(),code.end(),rom.begin()+0x150);
        rom[0x160]=0xf0; rom[0x161]=0x00; rom[0x162]=0xea; rom[0x163]=0x00; rom[0x164]=0xc0;
        rom[0x165]=0x18;rom[0x166]=0xf9;
        auto read=[](const char* path) {
            std::ifstream in(path,std::ios::binary|std::ios::ate);
            auto n=in.tellg();
            if(n<=0 || n>std::streampos(4*1024*1024))throw std::runtime_error("Bad replay fixture");
            std::vector<std::uint8_t> b(static_cast<std::size_t>(n));in.seekg(0);
            if(!in.read(reinterpret_cast<char*>(b.data()),static_cast<std::streamsize>(b.size())))
                throw std::runtime_error("Could not read replay fixture");
            return b;
        };
        auto write=[](const char* path,auto bytes) {
            std::ofstream out(path,std::ios::binary|std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));
            out.close();if(!out)throw std::runtime_error("Could not write replay fixture");
        };
        gb::Emulator e;std::string err;
        if(!e.loadRom(rom,err))throw std::runtime_error(err);
        if(command=="prepare") {e.runFrame();e.stepInstruction();write(argv[2],e.saveState());}
        else if(command=="verify") {if(!e.loadState(read(argv[2]),err))throw std::runtime_error(err);}
        else throw std::runtime_error("Unknown replay command");
        std::vector<std::uint8_t> stream;
        stream.reserve(300*(160*144*4+3216));
        auto le=[&](std::uint32_t x,unsigned n) {for(unsigned j=0;j<n;++j)stream.push_back(static_cast<std::uint8_t>(x>>(8*j)));};
        std::array<std::int16_t,4096> audio{};
        for(int i=0;i<300;++i) {
            e.setButton(gb::Button::A,i%7==0);e.setButton(gb::Button::Up,i%13<3);e.runFrame();
            for(auto pixel:e.framebuffer())le(pixel,4);
            auto n=e.readAudio(audio);le(static_cast<std::uint32_t>(n),4);
            for(std::size_t j=0;j<n;++j)le(static_cast<std::uint16_t>(audio[j]),2);
        }
        const auto final=e.saveState();
        // Compare the entire state plus a SHA-256 of every frame and every audio sample.
        // Store the full stream separately only while calculating the digest.
        std::vector<std::uint8_t> fingerprint=final;
        const auto audioVideo=gb::detail::digest(stream);
        fingerprint.insert(fingerprint.end(),audioVideo.begin(),audioVideo.end());
        if(command=="prepare")write(argv[3],fingerprint);
        else if(fingerprint!=read(argv[3]))throw std::runtime_error("300-frame replay did not match");
        std::cout<<(command=="prepare"?"300-frame reference prepared\n":"300-frame replay: state, framebuffer and stereo matched\n");
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
