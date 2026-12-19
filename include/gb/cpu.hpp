#pragma once

#include <cstdint>

namespace gb {

// SM83 interpreter. Each bus operation below corresponds to one machine cycle;
// register-only work has no extra bus cycle beyond the instruction fetch.
struct Cpu {
    std::uint8_t a{}, f{}, b{}, c{}, d{}, e{}, h{}, l{};
    std::uint16_t sp{}, pc{};
    bool halted{}, stopped{}, ime{};

    void reset(bool cgb) {
        *this = Cpu{};
        a = cgb ? 0x11 : 0x01;
        f = cgb ? 0x80 : 0xb0;
        b = 0;
        c = cgb ? 0 : 0x13;
        d = cgb ? 0xff : 0;
        e = cgb ? 0x56 : 0xd8;
        h = cgb ? 0 : 0x01;
        l = cgb ? 0x0d : 0x4d;
        sp = 0xfffe;
        pc = 0x0100;
    }

    [[nodiscard]] bool isLocked() const { return locked_; }

    template<class Archive> void state(Archive& ar) {
        ar(a, f, b, c, d, e, h, l, sp, pc, halted, stopped, ime,
           enablePending_, haltBug_, locked_);
    }

    template<class Bus> void step(Bus& bus) {
        if (locked_) {
            bus.cpuIdle();
            return;
        }
        if (stopped) {
            if (!bus.stopWake()) {
                bus.cpuIdle();
                return;
            }
            stopped = false;
        }
        const auto pending = static_cast<std::uint8_t>(bus.pendingInterrupts() & 31);
        if (halted) {
            if (!pending) {
                bus.cpuIdle();
                return;
            }
            halted = false;
        }
        if (ime && pending) {
            enterInterrupt(bus);
            return;
        }

        // Retire a previously executed EI after this instruction. DI and RETI
        // explicitly override that pending operation.
        const bool raiseIme = enablePending_;
        enablePending_ = false;
        const auto op = bus.cpuRead(pc);
        if (haltBug_) haltBug_ = false;
        else ++pc;
        execute(bus, op);
        if (raiseIme && op != 0xf3) ime = true;
    }

private:
    static constexpr unsigned Z = 0x80, N = 0x40, H = 0x20, C = 0x10;
    bool enablePending_{}, haltBug_{}, locked_{};

    [[nodiscard]] bool flag(unsigned mask) const { return (f & mask) != 0; }

    [[nodiscard]] std::uint16_t hl() const { return pair(h,l); }
    static std::uint16_t pair(std::uint8_t high, std::uint8_t low) {
        return static_cast<std::uint16_t>((unsigned(high) << 8) | low);
    }
    static void split(std::uint16_t val, std::uint8_t& high, std::uint8_t& low) {
        high = static_cast<std::uint8_t>(val >> 8);
        low = static_cast<std::uint8_t>(val);
    }
    [[nodiscard]] std::uint16_t rp(unsigned p) const {
        switch (p) {
            case 0: return pair(b,c);
            case 1: return pair(d,e);
            case 2: return hl();
            default: return sp;
        }
    }
    void setRp(unsigned p, std::uint16_t v) {
        switch (p) {
            case 0: split(v,b,c); break;
            case 1: split(v,d,e); break;
            case 2: split(v,h,l); break;
            default: sp = v; break;
        }
    }

    template<class Bus> std::uint8_t imm8(Bus& bus) {
        const auto v = bus.cpuRead(pc);
        ++pc;
        return v;
    }
    template<class Bus> std::uint16_t imm16(Bus& bus) {
        const auto lo = imm8(bus);
        return pair(imm8(bus), lo);
    }
    template<class Bus> void push(Bus& bus, std::uint16_t v) {
        --sp;
        bus.cpuWrite(sp, static_cast<std::uint8_t>(v >> 8));
        --sp;
        bus.cpuWrite(sp, static_cast<std::uint8_t>(v));
    }
    template<class Bus> std::uint16_t pop(Bus& bus) {
        const auto lo = bus.cpuRead(sp);
        ++sp;
        const auto hi = bus.cpuRead(sp);
        ++sp;
        return pair(hi, lo);
    }

    template<class Bus> void enterInterrupt(Bus& bus) {
        ime = false;
        enablePending_ = false;
        haltBug_ = false;
        bus.cpuIdle();
        bus.cpuIdle();
        // IE may be overwritten by the high byte when SP was zero. In
        // particular the selected interrupt can disappear before vectoring.
        --sp;
        bus.cpuWrite(sp, static_cast<std::uint8_t>(pc >> 8));
        const auto pending = static_cast<std::uint8_t>(bus.pendingInterrupts() & 31);
        std::uint8_t bit = 0;
        if (pending) {
            while ((pending & (1u << bit)) == 0) ++bit;
            bus.acknowledgeInterrupt(bit);
        }
        --sp;
        bus.cpuWrite(sp, static_cast<std::uint8_t>(pc));
        bus.cpuIdle();
        pc = pending ? static_cast<std::uint16_t>(0x40 + 8 * bit) : 0;
    }

    template<class Bus> std::uint8_t getR(Bus& bus, unsigned i) {
        switch (i) {
            case 0: return b;
            case 1: return c;
            case 2: return d;
            case 3: return e;
            case 4: return h;
            case 5: return l;
            case 6: return bus.cpuRead(hl());
            default: return a;
        }
    }
    template<class Bus> void setR(Bus& bus, unsigned i, std::uint8_t v) {
        switch (i) {
            case 0: b = v; break;
            case 1: c = v; break;
            case 2: d = v; break;
            case 3: e = v; break;
            case 4: h = v; break;
            case 5: l = v; break;
            case 6: bus.cpuWrite(hl(),v); break;
            default: a = v; break;
        }
    }

    [[nodiscard]] bool condition(unsigned i) const {
        switch (i) {
            case 0: return !flag(Z);
            case 1: return flag(Z);
            case 2: return !flag(C);
            default: return flag(C);
        }
    }
    static int displacement(std::uint8_t byte) {
        return byte < 128 ? int(byte) : int(byte)-256;
    }
    [[nodiscard]] std::uint16_t addSp(std::uint8_t byte) {
        f = static_cast<std::uint8_t>(((sp & 15u) + (byte & 15u) > 15u ? H : 0u)
             | ((sp & 255u) + unsigned(byte) > 255u ? C : 0u));
        return static_cast<std::uint16_t>(int(sp) + displacement(byte));
    }
    void alu(unsigned operation,std::uint8_t v) {
        unsigned carry = flag(C);
        unsigned lhs = a;
        unsigned rhs = v;
        unsigned out = 0;
        unsigned flags = 0;
        switch (operation) {
            case 0: carry = 0; [[fallthrough]];  // ADD
            case 1:                              // ADC
                out = lhs + rhs + carry;
                if ((lhs & 15u) + (rhs & 15u) + carry > 15u) flags |= H;
                if (out > 255) flags |= C;
                break;
            case 2: case 7: carry = 0; [[fallthrough]];  // SUB, CP
            case 3:                                    // SBC
                out = lhs - rhs - carry;
                flags = N;
                if ((lhs & 15u) < (rhs & 15u) + carry) flags |= H;
                if (lhs < rhs + carry) flags |= C;
                break;
            case 4: out = lhs & rhs; flags = H; break;
            case 5: out = lhs ^ rhs; break;
            case 6: out = lhs | rhs; break;
        }
        const auto lo = static_cast<std::uint8_t>(out);
        f = static_cast<std::uint8_t>(flags | (lo == 0 ? Z : 0));
        if (operation != 7) a = lo;
    }

    std::uint8_t rotate(unsigned kind,std::uint8_t v,bool setZero) {
        unsigned nextCarry = 0;
        unsigned result = v;
        const unsigned oldCarry = flag(C);
        switch (kind) {
            case 0: nextCarry = v >> 7; result = (unsigned(v) << 1) | nextCarry; break;
            case 1: nextCarry = v & 1; result = (v >> 1) | (nextCarry << 7); break;
            case 2: nextCarry = v >> 7; result = (unsigned(v) << 1) | oldCarry; break;
            case 3: nextCarry = v & 1; result = (v >> 1) | (oldCarry << 7); break;
            case 4: nextCarry = v >> 7; result = unsigned(v) << 1; break;
            case 5: nextCarry = v & 1; result = (v >> 1) | (v & 128); break;
            case 6: result = (unsigned(v) << 4) | (v >> 4); break;
            case 7: nextCarry = v & 1; result = v >> 1; break;
        }
        const auto lo = static_cast<std::uint8_t>(result);
        f = static_cast<std::uint8_t>((setZero && lo == 0 ? Z : 0) | (nextCarry ? C : 0));
        return lo;
    }

    void daa() {
        unsigned correction = 0;
        bool carry = flag(C);
        const auto subtract = flag(N);
        if (subtract) {
            if (flag(H)) correction |= 0x06;
            if (carry) correction |= 0x60;
            a = static_cast<std::uint8_t>(unsigned(a)-correction);
        } else {
            if (flag(H) || (a & 15) > 9) correction |= 0x06;
            if (carry || a > 0x99) {
                correction |= 0x60;
                carry = true;
            }
            a = static_cast<std::uint8_t>(a+correction);
        }
        f = static_cast<std::uint8_t>((!a ? Z : 0) | (subtract ? N : 0) | (carry ? C : 0));
    }

    template<class Bus> void prefixCb(Bus& bus) {
        const auto op = imm8(bus);
        const unsigned x = op >> 6, y = (op >> 3) & 7, z = op & 7;
        auto val = getR(bus,z);
        switch (x) {
            case 0: setR(bus,z,rotate(y,val,true)); break;
            case 1: f = static_cast<std::uint8_t>((f & C) | H | ((val & (1u << y)) ? 0 : Z)); break;
            case 2: setR(bus,z,static_cast<std::uint8_t>(val & ~(1u << y))); break;
            case 3: setR(bus,z,static_cast<std::uint8_t>(val | (1u << y))); break;
        }
    }

    template<class Bus> void execute(Bus& bus,std::uint8_t op) {
        const unsigned x = op >> 6, y = (op >> 3) & 7, z = op & 7;
        const unsigned p = y >> 1, q = y & 1;
        switch (x) {
            case 0:
                switch (z) {
                    case 0:
                        if (y == 0) return; // NOP
                        if (y == 1) { // LD (a16),SP
                            const auto addr = imm16(bus);
                            bus.cpuWrite(addr,static_cast<std::uint8_t>(sp));
                            bus.cpuWrite(static_cast<std::uint16_t>(addr+1),static_cast<std::uint8_t>(sp >> 8));
                        } else if (y == 2) { // STOP 0: advances past the padding without an extra M-cycle
                            ++pc;
                            if (!bus.switchSpeed()) stopped = true;
                        } else { // JR
                            const auto rel = imm8(bus);
                            if (y == 3 || condition(y-4)) {
                                bus.cpuIdle();
                                pc = static_cast<std::uint16_t>(int(pc)+displacement(rel));
                            }
                        }
                        return;
                    case 1:
                        if (!q) setRp(p,imm16(bus));
                        else {
                            const unsigned lhs = hl(), rhs = rp(p), sum = lhs+rhs;
                            bus.cpuIdle();
                            f = static_cast<std::uint8_t>((f & Z)
                                | ((lhs & 4095u) + (rhs & 4095u) > 4095u ? H : 0)
                                | (sum > 65535u ? C : 0));
                            setRp(2,static_cast<std::uint16_t>(sum));
                        }
                        return;
                    case 2: {
                        const auto addr = rp(p < 2 ? p : 2);
                        if (!q) bus.cpuWrite(addr,a); else a = bus.cpuRead(addr);
                        if (p >= 2) setRp(2,static_cast<std::uint16_t>(int(addr)+(p == 2 ? 1 : -1)));
                        return;
                    }
                    case 3:
                        bus.cpuIdle();
                        setRp(p,static_cast<std::uint16_t>(int(rp(p))+(q ? -1 : 1)));
                        return;
                    case 4: case 5: {
                        const auto v = getR(bus,y);
                        const auto result = static_cast<std::uint8_t>(int(v)+(z == 4 ? 1 : -1));
                        const auto half = z == 4 ? ((v & 15) == 15) : ((v & 15) == 0);
                        f = static_cast<std::uint8_t>((f & C) | (!result ? Z : 0) | (z == 5 ? N : 0) | (half ? H : 0));
                        setR(bus,y,result);
                        return;
                    }
                    case 6: setR(bus,y,imm8(bus)); return;
                    case 7:
                        if (y < 4) a = rotate(y,a,false);
                        else if (y == 4) daa();
                        else if (y == 5) { a = static_cast<std::uint8_t>(~a); f = static_cast<std::uint8_t>(f | N | H); }
                        else if (y == 6) f = static_cast<std::uint8_t>((f & Z) | C);
                        else f = static_cast<std::uint8_t>((f & Z) | (flag(C) ? 0 : C));
                        return;
                }
                break;
            case 1:
                if (op == 0x76) {
                    if (!ime && (bus.pendingInterrupts() & 31)) haltBug_ = true;
                    else halted = true;
                } else setR(bus,y,getR(bus,z));
                return;
            case 2:
                alu(y,getR(bus,z));
                return;
            case 3:
                switch (z) {
                    case 0:
                        if (y < 4) {
                            bus.cpuIdle();
                            if (condition(y)) { pc = pop(bus); bus.cpuIdle(); }
                        } else if (y == 4) bus.cpuWrite(static_cast<std::uint16_t>(0xff00u + imm8(bus)),a);
                        else if (y == 5) {
                            const auto byte = imm8(bus);
                            bus.cpuIdle();
                            bus.cpuIdle();
                            sp = addSp(byte);
                        } else if (y == 6) a = bus.cpuRead(static_cast<std::uint16_t>(0xff00u + imm8(bus)));
                        else {
                            const auto byte = imm8(bus);
                            bus.cpuIdle();
                            setRp(2,addSp(byte));
                        }
                        return;
                    case 1:
                        if (!q) {
                            const auto v = pop(bus);
                            if (p < 3) setRp(p,v);
                            else { split(v,a,f); f &= 0xf0; }
                        } else {
                            switch (p) {
                                case 0: pc = pop(bus); bus.cpuIdle(); break;
                                case 1: pc = pop(bus); bus.cpuIdle(); ime = true; break;
                                case 2: pc = hl(); break;
                                case 3: bus.cpuIdle(); sp = hl(); break;
                            }
                        }
                        return;
                    case 2:
                        if (y < 4) {
                            const auto addr = imm16(bus);
                            if (condition(y)) { bus.cpuIdle(); pc = addr; }
                        } else if (y == 4) bus.cpuWrite(static_cast<std::uint16_t>(0xff00u+c),a);
                        else if (y == 5) bus.cpuWrite(imm16(bus),a);
                        else if (y == 6) a = bus.cpuRead(static_cast<std::uint16_t>(0xff00u+c));
                        else a = bus.cpuRead(imm16(bus));
                        return;
                    case 3:
                        if (y == 0) { const auto addr=imm16(bus); bus.cpuIdle(); pc=addr; }
                        else if (y == 1) prefixCb(bus);
                        else if (y == 6) { ime=false; enablePending_=false; }
                        else if (y == 7) enablePending_=!ime;
                        else locked_=true;
                        return;
                    case 4:
                        if (y < 4) {
                            const auto addr = imm16(bus);
                            if (condition(y)) { bus.cpuIdle(); push(bus,pc); pc=addr; }
                        } else locked_=true;
                        return;
                    case 5:
                        if (!q) {
                            bus.cpuIdle();
                            push(bus,p < 3 ? rp(p) : pair(a,static_cast<std::uint8_t>(f & 0xf0)));
                        } else if (p == 0) {
                            const auto addr = imm16(bus);
                            bus.cpuIdle();
                            push(bus,pc);
                            pc = addr;
                        } else locked_=true;
                        return;
                    case 6: alu(y,imm8(bus)); return;
                    case 7: bus.cpuIdle(); push(bus,pc); pc=static_cast<std::uint16_t>(8*y); return;
                }
                break;
        }
    }
};

} // namespace gb
