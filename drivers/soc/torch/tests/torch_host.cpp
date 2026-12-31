// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "TorchCore.h"
#include <assert.h>
#include <stdio.h>
using namespace sm8750torch;
struct Fake {
    uint8_t reg[256] = {}; unsigned writes=0, reads=0; bool corrupt=false;
    uint8_t hotAtLowest = 0, thrsh1Lowered = 0xff;   // STATUS2 bits the module reports with both thresholds at their lowest
    static bool read(void *p, uint8_t r, uint8_t *v, unsigned n) {
        auto &f=*static_cast<Fake *>(p); ++f.reads;
        memcpy(v,f.reg+r,n); if (f.corrupt && r==kRegItarget0) *v ^= 1;
        if (r==kRegStatus2 && n==1 && f.hotAtLowest && f.reg[kRegThermThrsh2]==0) { *v |= f.hotAtLowest; f.thrsh1Lowered = f.reg[kRegThermThrsh1]; }
        return true;
    }
    static bool write(void *p,uint8_t r,uint8_t v) {
        auto &f=*static_cast<Fake *>(p); ++f.writes; f.reg[r]=v; return true;
    }
    Bus bus() { return {this,read,write}; }
};
static constexpr Lamp kErhai{0x0f, 1000};   // both LED pairs, 2 x 500 mA
static constexpr Lamp kMiro{0x03, 250};     // torch_0 and torch_1 only, 2 x 125 mA
int main() {
    static_assert(kDefaultLevel==0);
    static_assert(lampChannels(kErhai.mask)==4 && lampChannels(kMiro.mask)==2);
    Fake f; Controller c(f.bus()); c.setLamp(kErhai);
    for (unsigned ma=20;ma<=1000;ma+=20) {
        auto r=c.on(itargetForMa(ma,4),clampForMa(1000,4));
        assert(r.ok && r.writes==r.readbacks && f.reg[kRegChanEn]==0x0f);
        for(unsigned ch=0;ch<4;++ch) assert(f.reg[kRegItarget0+ch]==ma/20-1);
        assert(maForItarget(itargetForMa(ma,4),4)==ma);
    }
    f.corrupt=true; assert(!c.on(19,49).ok); f.corrupt=false;
    auto off=c.off(); assert(off.ok && off.writes==off.readbacks && !f.reg[kRegChanEn]);
    // miro: the two wired channels at 125 mA each; the other two are never enabled or written.
    Fake m; Controller mc(m.bus()); mc.setLamp(kMiro);
    auto mr=mc.on(itargetForMa(250,2),clampForMa(250,2));
    assert(mr.ok && m.reg[kRegChanEn]==0x03 && m.reg[kRegItarget0]==24 && m.reg[kRegItarget0+1]==24);
    assert(m.reg[kRegItarget0+2]==0 && m.reg[kRegItarget0+3]==0);
    assert(maForItarget(24,2)==250 && clampForMa(250,2)==24);
    auto moff=mc.off(); assert(moff.ok && !m.reg[kRegChanEn]);
    Torch torch(f.bus(), kErhai);
    assert(torch.request(1,400,1).lit);
    f.reg[kRegStatus2]=kSts2Otst1;
    assert(!torch.poll(2).lit && !f.reg[kRegChanEn]);
    Fake hot; hot.reg[kRegStatus2]=kSts2Otst2; Torch guarded(hot.bus(), kErhai);
    assert(!guarded.request(1,400,1).lit);
    Fake shorted; shorted.reg[kRegStatus1]=1; Torch fault(shorted.bus(), kErhai);
    assert(!fault.request(1,400,1).lit && !shorted.reg[kRegChanEn]);
    // erhai under Linux, both LEDs lit: the second pair's channels read open, the real-time fault bit set. It stays on.
    Fake open; open.reg[kRegStatus1]=0x28; open.reg[kRegIntRtSts]=0x49; Torch half(open.bus(), kErhai);
    assert(half.request(1,kErhai.maxMa,0).lit && half.poll(1000).lit && open.reg[kRegChanEn]==0x0f);
    // No duration: lit until turned off, at the rated current when none is asked for.
    Fake idle; Torch steady(idle.bus(), kErhai);
    assert(steady.request(1,kErhai.maxMa,0).lit && steady.poll(1000000).lit && steady.ma()==kErhai.maxMa);
    // Warm at the lowest thresholds: OTST2 allows 500 mA in all, OTST1 1000 mA; the thresholds go back as found.
    Fake warm; warm.reg[kRegThermThrsh1]=5; warm.reg[kRegThermThrsh2]=4; warm.hotAtLowest=kSts2Otst2; Torch derated(warm.bus(), kErhai);
    auto lit=derated.request(1,kErhai.maxMa,0);
    assert(lit.lit && lit.ma==500 && lit.ceilingMa==500 && warm.reg[kRegThermThrsh1]==5 && warm.reg[kRegThermThrsh2]==4);
    assert(warm.thrsh1Lowered==0);
    Fake v01; v01.hotAtLowest=kSts2Otst1; Torch older(v01.bus(), kErhai); Survey s01; s01.revision=kRevisionV0p1; older.checkBootState(0,s01);
    assert(older.request(1,kErhai.maxMa,0).ma==1000 && v01.thrsh1Lowered==kOtst1MinV0p1);
    // miro: the lamp's rating is 250 mA over channels 0 and 1, and a 0 request is off.
    Fake mi; Torch mt(mi.bus(), kMiro);
    auto mo=mt.request(1,0,0);
    assert(!mo.lit && mo.ma==0 && !mi.reg[kRegChanEn]);
    assert(mt.request(1,kMiro.maxMa,0).lit && mi.reg[kRegChanEn]==0x03 && mt.ma()==250);
    puts("four-channel torch: PASS");
}
