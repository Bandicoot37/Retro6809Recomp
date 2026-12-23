#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <iterator>
#include <algorithm>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#if !defined(__x86_64__) && !defined(_M_X64)
#error This prototype requires an x86-64 host
#endif

#if defined(TEST_WIN_ABI) && !defined(_WIN32)
#define JIT_ABI __attribute__((ms_abi))
#else
#define JIT_ABI
#endif
#if defined(_WIN32) || defined(TEST_WIN_ABI)
#define JIT_WINDOWS_ABI 1
#endif

// Original generic 6809 compatibility prototype. The 6309 extensions are not yet implemented.
using u8=uint8_t; using u16=uint16_t; using u32=uint32_t;
enum { C=1,V=2,Z=4,N=8,I=16,H=32,F=64,E=128 };
struct Cpu {
    std::array<u8,65536> mem{};
    u8 a=0,b=0,dp=0,cc=I|F;
    u16 x=0,y=0,u=0,s=0,pc=0;
    uint64_t cycles=0, instructions=0;
    u32 romStart=65536,romEnd=65536; // half-open immutable code region
    bool fault=false;
    u16 faultAddr=0;
    bool code(u16 p) const { return p>=romStart && p<romEnd; }
    void write(u16 p,u8 v) {
        if(code(p)){fault=true; faultAddr=p; return;}
        mem[p]=v;
    }
    void load(u16 base,const std::vector<u8>& bytes) {
        if(bytes.empty() || bytes.size()>65536u-base) throw std::runtime_error("invalid ROM size/base");
        std::copy(bytes.begin(),bytes.end(),mem.begin()+base);
        romStart=base; romEnd=base+u32(bytes.size()); pc=base;
    }
};
static void nz8(Cpu* c,u8 v) {
    c->cc=u8((c->cc&~(N|Z|V))|(v==0?Z:0)|(v&128?N:0));
}
static void nz16(Cpu* c,u16 v) {
    c->cc=u8((c->cc&~(N|Z|V))|(v==0?Z:0)|(v&0x8000?N:0));
}
static void add8(Cpu* c,u8& a,u8 b) {
    unsigned sum=unsigned(a)+b; u8 r=u8(sum);
    c->cc=u8((c->cc&~(H|N|Z|V|C))|
        (((a&15)+(b&15)>15)?H:0)|(r&128?N:0)|(r==0?Z:0)|
        ((~(a^b)&(a^r)&128)?V:0)|(sum>255?C:0)); a=r;
}
static u8 sub8(Cpu* c,u8 a,u8 b) {
    u8 r=u8(a-b);
    c->cc=u8((c->cc&~(N|Z|V|C))|(r&128?N:0)|(r==0?Z:0)|
        (((a^b)&(a^r)&128)?V:0)|(a<b?C:0)); return r;
}
static void tick(Cpu* c,u32 next,unsigned cyc) {
    c->pc=u16(next); c->cycles+=cyc; ++c->instructions;
}
static int sx8(u8 v){return v<128?int(v):int(v)-256;}
static int sx16(u16 v){return v<32768?int(v):int(v)-65536;}
static u16 read16(const Cpu* c,u16 p){return u16((u16(c->mem[p])<<8)|c->mem[u16(p+1)]);}
static u16& indexReg(Cpu* c,unsigned r){
    switch(r&3){case 0:return c->x;case 1:return c->y;case 2:return c->u;default:return c->s;}
}
static u16 get16(Cpu* c,unsigned r){
    switch(r){case 0:return u16((u16(c->a)<<8)|c->b);case 1:return c->x;
        case 2:return c->y;case 3:return c->u;default:return c->s;}
}
static void put16(Cpu* c,unsigned r,u16 v){
    if(r==0){c->a=u8(v>>8);c->b=u8(v);}
    else if(r==1)c->x=v;else if(r==2)c->y=v;else if(r==3)c->u=v;else c->s=v;
}
// An indexed operand is packed as [additional cycles:8][postbyte:8][extension:16].
// Only documented MC6809 encodings reach the execution helpers.
struct EA {u16 address;u16* reg=nullptr;u16 updated=0;void commit()const{if(reg)*reg=updated;}};
static EA indexed(Cpu* c,u32 o,u32 next) {
    u8 post=u8(o>>16);
    u16& r=indexReg(c,post>>5);
    int offset=0;EA e{r};
    if(!(post&0x80)){
        int small=post&31;offset=small>=16?small-32:small;
        e.address=u16(r+offset);return e;
    }
    const bool indirect=post&0x10;
    switch(post&15){
        case 0:e.reg=&r;e.updated=u16(r+1);break;
        case 1:e.reg=&r;e.updated=u16(r+2);break;
        case 2:e.reg=&r;e.updated=u16(r-1);e.address=e.updated;break;
        case 3:e.reg=&r;e.updated=u16(r-2);e.address=e.updated;break;
        case 4:break;
        case 5:e.address=u16(r+sx8(c->b));break;
        case 6:e.address=u16(r+sx8(c->a));break;
        case 8:e.address=u16(r+sx8(u8(o)));break;
        case 9:e.address=u16(r+sx16(u16(o)));break;
        case 11:e.address=u16(r+sx16(get16(c,0)));break;
        case 12:e.address=u16(next+sx8(u8(o)));break;
        case 13:e.address=u16(next+sx16(u16(o)));break;
        case 15:e.address=u16(o);break;
        default:break; // rejected by decoder
    }
    if(indirect)e.address=read16(c,e.address);
    return e;
}
enum class Mode{Imm,Direct,Extended,Indexed};
template<Mode M> static EA effective(Cpu* c,u32 o,u32 next) {
    if constexpr(M==Mode::Direct)return {u16((u16(c->dp)<<8)|u8(o))};
    else if constexpr(M==Mode::Indexed)return indexed(c,o,next);
    else return {u16(o)};
}
template<Mode M> static unsigned extra(u32 o){if constexpr(M==Mode::Indexed)return o>>24;else return 0;}
template<Mode M> static u8 val(Cpu* c,u32 o,u32 next){
    if constexpr(M==Mode::Imm)return u8(o);
    else{auto e=effective<M>(c,o,next);e.commit();return c->mem[e.address];}
}
template<Mode M> static u16 val16(Cpu* c,u32 o,u32 next){
    if constexpr(M==Mode::Imm)return u16(o);
    else{auto e=effective<M>(c,o,next);e.commit();return read16(c,e.address);}
}
static bool writable(Cpu* c,u16 p) {
    if(c->code(p)){c->fault=true;c->faultAddr=p;return false;}return true;
}
static bool write16(Cpu* c,u16 p,u16 v){
    if(!writable(c,p)||!writable(c,u16(p+1)))return false;
    c->mem[p]=u8(v>>8);c->mem[u16(p+1)]=u8(v);return true;
}
enum class Alu{Load,Store,Add,Adc,Sub,Sbc,Cmp,And,Or,Eor,Bit};
static void adc8(Cpu* c,u8& a,u8 b){
    unsigned carry=(c->cc&C)?1:0,sum=unsigned(a)+b+carry;u8 r=u8(sum);
    c->cc=u8((c->cc&~(H|N|Z|V|C))|
        (((a&15)+(b&15)+carry>15)?H:0)|(r&128?N:0)|(r==0?Z:0)|
        ((~(a^b)&(a^r)&128)?V:0)|(sum>255?C:0));a=r;
}
static u8 sbc8(Cpu* c,u8 a,u8 b){
    unsigned sub=unsigned(b)+((c->cc&C)?1:0);u8 r=u8(unsigned(a)-sub);
    c->cc=u8((c->cc&~(N|Z|V|C))|(r&128?N:0)|(r==0?Z:0)|
        (((a^b)&(a^r)&128)?V:0)|(unsigned(a)<sub?C:0));return r;
}
template<bool B,Alu A,Mode M,unsigned Cy> static void JIT_ABI alu(Cpu* c,u32 o,u32 next) {
    u8& r=B?c->b:c->a;
    if constexpr(A==Alu::Store) {
        auto e=effective<M>(c,o,next);
        if(!writable(c,e.address))return;
        e.commit();c->mem[e.address]=r;nz8(c,r);
    } else {
        u8 v=val<M>(c,o,next);
        if constexpr(A==Alu::Load){r=v;nz8(c,r);}
        if constexpr(A==Alu::Add) add8(c,r,v);
        if constexpr(A==Alu::Adc) adc8(c,r,v);
        if constexpr(A==Alu::Sub) r=sub8(c,r,v);
        if constexpr(A==Alu::Sbc) r=sbc8(c,r,v);
        if constexpr(A==Alu::Cmp) (void)sub8(c,r,v);
        if constexpr(A==Alu::And){r&=v;nz8(c,r);}
        if constexpr(A==Alu::Or){r|=v;nz8(c,r);}
        if constexpr(A==Alu::Eor){r^=v;nz8(c,r);}
        if constexpr(A==Alu::Bit) nz8(c,u8(r&v));
    }
    tick(c,next,Cy+extra<M>(o));
}
template<bool Add> static u16 math16(Cpu* c,u16 a,u16 b){
    u32 result=Add?u32(a)+b:u32(a)-b;u16 r=u16(result);
    bool overflow=Add?bool(~(a^b)&(a^r)&0x8000):bool((a^b)&(a^r)&0x8000);
    c->cc=u8((c->cc&~(N|Z|V|C))|(r&0x8000?N:0)|(r==0?Z:0)|
        (overflow?V:0)|((Add?result>65535:a<b)?C:0));return r;
}
template<unsigned Reg,Alu A,Mode M,unsigned Cy> static void JIT_ABI wordalu(Cpu* c,u32 o,u32 next){
    if constexpr(A==Alu::Store){
        auto e=effective<M>(c,o,next);
        if(!writable(c,e.address)||!writable(c,u16(e.address+1)))return;
        e.commit();u16 value=get16(c,Reg);
        if(!write16(c,e.address,value))return;
        nz16(c,value);
    }else{
        u16 v=val16<M>(c,o,next);
        u16 old=get16(c,Reg);
        if constexpr(A==Alu::Load){put16(c,Reg,v);nz16(c,v);}
        if constexpr(A==Alu::Add)put16(c,Reg,math16<true>(c,old,v));
        if constexpr(A==Alu::Sub)put16(c,Reg,math16<false>(c,old,v));
        if constexpr(A==Alu::Cmp)(void)math16<false>(c,old,v);
    }
    tick(c,next,Cy+extra<M>(o));
}
template<unsigned R> static void JIT_ABI lea(Cpu* c,u32 o,u32 next){
    auto e=indexed(c,o,next);e.commit();put16(c,R,e.address);
    if constexpr(R==1||R==2)c->cc=u8((c->cc&~Z)|(e.address==0?Z:0));
    tick(c,next,4+extra<Mode::Indexed>(o));
}
template<bool B,int Kind> static void JIT_ABI unary(Cpu* c,u32,u32 next) {
    u8& r=B?c->b:c->a; u8 old=r;
    if constexpr(Kind==0){r=u8(r+1);nz8(c,r);if(old==127)c->cc|=V;}
    if constexpr(Kind==1){r=u8(r-1);nz8(c,r);if(old==128)c->cc|=V;}
    if constexpr(Kind==2){r=0;nz8(c,r);c->cc&=~C;}
    if constexpr(Kind==3){nz8(c,r);}
    tick(c,next,2);
}
static void JIT_ABI nop(Cpu* c,u32,u32 next){tick(c,next,2);}
template<bool Or> static void JIT_ABI ccop(Cpu* c,u32 o,u32 next){
    if constexpr(Or)c->cc|=u8(o);else c->cc&=u8(o);tick(c,next,3);
}
template<unsigned Cond> static bool condition(u8 cc) {
    const bool n=cc&N,z=cc&Z,v=cc&V,carry=cc&C;
    if constexpr(Cond==0)return true;
    else if constexpr(Cond==1)return false;
    else if constexpr(Cond==2)return !carry&&!z;
    else if constexpr(Cond==3)return carry||z;
    else if constexpr(Cond==4)return !carry;
    else if constexpr(Cond==5)return carry;
    else if constexpr(Cond==6)return !z;
    else if constexpr(Cond==7)return z;
    else if constexpr(Cond==8)return !v;
    else if constexpr(Cond==9)return v;
    else if constexpr(Cond==10)return !n;
    else if constexpr(Cond==11)return n;
    else if constexpr(Cond==12)return n==v;
    else if constexpr(Cond==13)return n!=v;
    else if constexpr(Cond==14)return !z&&n==v;
    else if constexpr(Cond==15)return z||n!=v;
    else return false;
}
template<unsigned Cond> static void JIT_ABI branch(Cpu* c,u32 o,u32 next){
    tick(c,condition<Cond>(c->cc)?o:next,3);
}
template<unsigned Cond> static void JIT_ABI longbranch(Cpu* c,u32 o,u32 next){
    bool take=condition<Cond>(c->cc);tick(c,take?o:next,take?6:5);
}
static void JIT_ABI lbra(Cpu* c,u32 o,u32){tick(c,o,5);}
template<Mode M,unsigned Cy> static void JIT_ABI jump(Cpu* c,u32 o,u32 next){
    auto e=effective<M>(c,o,next);e.commit();tick(c,e.address,Cy+extra<M>(o));
}
static bool push16(Cpu* c,u16 value){
    u16 lo=u16(c->s-1), hi=u16(c->s-2);
    if(!writable(c,lo)||!writable(c,hi))return false;
    c->mem[lo]=u8(value);c->mem[hi]=u8(value>>8);c->s=hi;return true;
}
template<Mode M,unsigned Cy> static void JIT_ABI jsr(Cpu* c,u32 o,u32 next){
    auto e=effective<M>(c,o,next);
    u16 sp=e.reg==&c->s?e.updated:c->s;
    if(!writable(c,u16(sp-1))||!writable(c,u16(sp-2)))return;
    e.commit();if(push16(c,u16(next)))tick(c,e.address,Cy+extra<M>(o));
}
template<unsigned Cy> static void JIT_ABI relsub(Cpu* c,u32 o,u32 next){
    if(push16(c,u16(next)))tick(c,o,Cy);
}
static void JIT_ABI rts(Cpu* c,u32,u32){
    u16 target=read16(c,c->s);c->s=u16(c->s+2);tick(c,target,5);
}
static unsigned stackBytes(u8 mask){
    unsigned n=0;for(unsigned bit=0;bit<8;bit++)if(mask&(1u<<bit))n+=bit>=4?2:1;
    return n;
}
template<bool U,bool Pull> static void JIT_ABI stackop(Cpu* c,u32 operand,u32 next){
    u8 m=u8(operand);u16& sp=U?c->u:c->s;u16& alternate=U?c->s:c->u;
    unsigned n=stackBytes(m);
    if constexpr(!Pull){
        for(unsigned i=1;i<=n;i++)if(!writable(c,u16(sp-i)))return;
        auto p8=[&](u8 v){sp=u16(sp-1);c->mem[sp]=v;};
        auto p16=[&](u16 v){p8(u8(v));p8(u8(v>>8));};
        if(m&128)p16(u16(next));
        if(m&64)p16(alternate);
        if(m&32)p16(c->y);
        if(m&16)p16(c->x);
        if(m&8)p8(c->dp);
        if(m&4)p8(c->b);
        if(m&2)p8(c->a);
        if(m&1)p8(c->cc);
    }else{
        auto p8=[&](){u8 v=c->mem[sp];sp=u16(sp+1);return v;};
        auto p16=[&](){u16 h=p8();return u16((h<<8)|p8());};
        if(m&1)c->cc=p8();
        if(m&2)c->a=p8();
        if(m&4)c->b=p8();
        if(m&8)c->dp=p8();
        if(m&16)c->x=p16();
        if(m&32)c->y=p16();
        if(m&64)alternate=p16();
        if(m&128)next=p16();
    }
    tick(c,next,5+n);
}
static bool transferReg(unsigned i){return i<=5||(i>=8&&i<=11);}
static u16 getTransfer(Cpu* c,unsigned r,u16 next){
    if(r<=4)return get16(c,r);
    switch(r){case 5:return next;case 8:return c->a;case 9:return c->b;
        case 10:return c->cc;default:return c->dp;}
}
static void putTransfer(Cpu* c,unsigned r,u16 v,u32& next){
    if(r<=4)put16(c,r,v);
    else switch(r){case 5:next=v;break;case 8:c->a=u8(v);break;
        case 9:c->b=u8(v);break;case 10:c->cc=u8(v);break;case 11:c->dp=u8(v);break;}
}
template<bool Exchange> static void JIT_ABI transfer(Cpu* c,u32 o,u32 next){
    unsigned src=(o>>4)&15,dst=o&15;
    u16 source=getTransfer(c,src,u16(next)),dest=getTransfer(c,dst,u16(next));
    putTransfer(c,dst,source,next);
    if constexpr(Exchange)putTransfer(c,src,dest,next);
    tick(c,next,Exchange?8:6);
}

using Op=void(JIT_ABI *)(Cpu*,u32,u32);
struct Decoded {Op fn=nullptr; u32 operand=0,next=0; bool end=false;};
template<bool B,Mode M,unsigned Cy> static Op decodeAlu(unsigned low) {
    switch(low){
        case 0:return &alu<B,Alu::Sub,M,Cy>;
        case 1:return &alu<B,Alu::Cmp,M,Cy>;
        case 2:return &alu<B,Alu::Sbc,M,Cy>;
        case 4:return &alu<B,Alu::And,M,Cy>;
        case 5:return &alu<B,Alu::Bit,M,Cy>;
        case 6:return &alu<B,Alu::Load,M,Cy>;
        case 7:if constexpr(M!=Mode::Imm)return &alu<B,Alu::Store,M,Cy>; else return nullptr;
        case 8:return &alu<B,Alu::Eor,M,Cy>;
        case 9:return &alu<B,Alu::Adc,M,Cy>;
        case 10:return &alu<B,Alu::Or,M,Cy>;
        case 11:return &alu<B,Alu::Add,M,Cy>;
        default:return nullptr;
    }
}
struct Selection {Op fn=nullptr;bool wide=false,end=false;};
template<Mode M> static Selection family(u8 op,u8 prefix) {
    constexpr unsigned cyc8=M==Mode::Imm?2:M==Mode::Extended?5:4;
    constexpr unsigned ldcy=cyc8+1,mathcy=cyc8+2;
    unsigned low=op&15;bool b=op>=0xc0;
    if(prefix==0x10){
        if(!b&&low==3)return {wordalu<0,Alu::Cmp,M,mathcy+1>,true,false};
        if(!b&&low==12)return {wordalu<2,Alu::Cmp,M,mathcy+1>,true,false};
        if(!b&&low==14)return {wordalu<2,Alu::Load,M,ldcy+1>,true,false};
        if(b&&low==14)return {wordalu<4,Alu::Load,M,ldcy+1>,true,false};
        if constexpr(M!=Mode::Imm){
            if(!b&&low==15)return {wordalu<2,Alu::Store,M,ldcy+1>,true,true};
            if(b&&low==15)return {wordalu<4,Alu::Store,M,ldcy+1>,true,true};
        }
        return {};
    }
    if(prefix==0x11){
        if(!b&&low==3)return {wordalu<3,Alu::Cmp,M,mathcy+1>,true,false};
        if(!b&&low==12)return {wordalu<4,Alu::Cmp,M,mathcy+1>,true,false};
        return {};
    }
    if(low==3)return b?Selection{wordalu<0,Alu::Add,M,mathcy>,true,false}:Selection{wordalu<0,Alu::Sub,M,mathcy>,true,false};
    if(low==12)return b?Selection{wordalu<0,Alu::Load,M,ldcy>,true,false}:Selection{wordalu<1,Alu::Cmp,M,mathcy>,true,false};
    if(low==14)return b?Selection{wordalu<3,Alu::Load,M,ldcy>,true,false}:Selection{wordalu<1,Alu::Load,M,ldcy>,true,false};
    if constexpr(M!=Mode::Imm){
        if(b&&low==13)return {wordalu<0,Alu::Store,M,ldcy>,true,true};
        if(!b&&low==13){constexpr unsigned jsrCyc=M==Mode::Extended?8:7;return {jsr<M,jsrCyc>,false,true};}
        if(low==15)return b?Selection{wordalu<3,Alu::Store,M,ldcy>,true,true}:Selection{wordalu<1,Alu::Store,M,ldcy>,true,true};
    }
    return {b?decodeAlu<true,M,cyc8>(low):decodeAlu<false,M,cyc8>(low),false,low==7};
}
static const Op branches[]={branch<0>,branch<1>,branch<2>,branch<3>,branch<4>,branch<5>,branch<6>,branch<7>,branch<8>,branch<9>,branch<10>,branch<11>,branch<12>,branch<13>,branch<14>,branch<15>};
static const Op longbranches[]={longbranch<0>,longbranch<1>,longbranch<2>,longbranch<3>,longbranch<4>,longbranch<5>,longbranch<6>,longbranch<7>,longbranch<8>,longbranch<9>,longbranch<10>,longbranch<11>,longbranch<12>,longbranch<13>,longbranch<14>,longbranch<15>};
// Returns extra timing and extension length for documented indexed postbytes.
static bool indexFormat(u8 post,unsigned& cycles,unsigned& bytes){
    cycles=0;bytes=0;
    if(!(post&0x80)){cycles=1;return true;}
    bool ind=post&0x10;unsigned mode=post&15;
    switch(mode){
        case 0:case 2:if(ind)return false;cycles=2;break;
        case 1:case 3:cycles=3;break;
        case 4:break;
        case 5:case 6:cycles=1;break;
        case 8:cycles=1;bytes=1;break;
        case 9:cycles=4;bytes=2;break;
        case 11:cycles=4;break;
        case 12:cycles=1;bytes=1;break;
        case 13:cycles=5;bytes=2;break;
        case 15:if(post!=0x9f)return false;cycles=5;bytes=2;return true;
        default:return false;
    }
    if(ind)cycles+=3;
    return true;
}
static Decoded decode(const Cpu& c,u16 start) {
    u32 p=start;
    auto get=[&]()->u8{
        if(p>=65536 || p<c.romStart || p>=c.romEnd)throw std::runtime_error("truncated/unmapped code");
        return c.mem[p++];
    };
    auto word=[&]()->u16{u16 h=get();return u16((h<<8)|get());};
    auto indexOperand=[&](){
        u8 post=get();unsigned cycles=0,bytes=0;
        if(!indexFormat(post,cycles,bytes))throw std::runtime_error("reserved indexed postbyte");
        u16 ext=0;if(bytes==1)ext=get();else if(bytes==2)ext=word();
        return (u32(cycles)<<24)|(u32(post)<<16)|ext;
    };
    try {
        u8 op=get(),prefix=0;Decoded d;
        if(op==0x10||op==0x11){prefix=op;op=get();}
        auto imm=[&](Op fn){d.fn=fn;d.operand=get();};
        auto w=[&](Op fn){d.fn=fn;d.operand=word();};
        auto idx=[&](Op fn){d.fn=fn;d.operand=indexOperand();};
        if(prefix==0x10&&op>=0x21&&op<=0x2f){int off=sx16(word());d.fn=longbranches[op&15];d.operand=u16(p+off);d.end=true;}
        else if(op>=0x80&&(prefix||op!=0x8d)){
            unsigned mode=(op>>4)&3;Selection a;
            if(mode==0)a=family<Mode::Imm>(op,prefix);
            else if(mode==1)a=family<Mode::Direct>(op,prefix);
            else if(mode==2)a=family<Mode::Indexed>(op,prefix);
            else a=family<Mode::Extended>(op,prefix);
            if(a.fn){
                d.fn=a.fn;d.end=a.end;
                if(mode==2)d.operand=indexOperand();
                else if(mode==3||(mode==0&&a.wide))d.operand=word();
                else d.operand=get();
            }
        }
        else if(prefix)return {};
        else if(op>=0x20&&op<=0x2f){int off=sx8(get());d.fn=branches[op&15];d.operand=u16(p+off);d.end=true;}
        else switch(op){
            case 0x12:d.fn=nop;break;
            case 0x16:{int off=sx16(word());d.fn=lbra;d.operand=u16(p+off);d.end=true;break;}
            case 0x17:{int off=sx16(word());d.fn=relsub<9>;d.operand=u16(p+off);d.end=true;break;}
            case 0x1a:imm(ccop<true>);break;
            case 0x1c:imm(ccop<false>);break;
            case 0x1e:case 0x1f:{
                u8 post=get();unsigned src=post>>4,dst=post&15;
                if(!transferReg(src)||!transferReg(dst)||(src<8)!=(dst<8))return {};
                d.fn=op==0x1e?transfer<true>:transfer<false>;d.operand=post;
                d.end=dst==5||(op==0x1e&&src==5);break;
            }
            case 0x30:idx(lea<1>);break;case 0x31:idx(lea<2>);break;
            case 0x32:idx(lea<4>);break;case 0x33:idx(lea<3>);break;
            case 0x34:imm(stackop<false,false>);d.end=true;break;
            case 0x35:imm(stackop<false,true>);d.end=true;break;
            case 0x36:imm(stackop<true,false>);d.end=true;break;
            case 0x37:imm(stackop<true,true>);d.end=true;break;
            case 0x39:d.fn=rts;d.end=true;break;
            case 0x4c:d.fn=unary<false,0>;break;case 0x5c:d.fn=unary<true,0>;break;
            case 0x4a:d.fn=unary<false,1>;break;case 0x5a:d.fn=unary<true,1>;break;
            case 0x4f:d.fn=unary<false,2>;break;case 0x5f:d.fn=unary<true,2>;break;
            case 0x4d:d.fn=unary<false,3>;break;case 0x5d:d.fn=unary<true,3>;break;
            case 0x0e:imm(jump<Mode::Direct,3>);d.end=true;break;
            case 0x6e:idx(jump<Mode::Indexed,3>);d.end=true;break;
            case 0x7e:w(jump<Mode::Extended,4>);d.end=true;break;
            case 0x8d:{int off=sx8(get());d.fn=relsub<7>;d.operand=u16(p+off);d.end=true;break;}
            default:break;
        }
        d.next=u16(p);return d;
    } catch(const std::runtime_error&){return {};}
}
class Executable {
    void* ptr=nullptr;
    size_t bytes=0;
public:
    using Func=void(JIT_ABI *)(Cpu*);
    explicit Executable(const std::vector<u8>& code) {
        bytes=code.size();
#ifdef _WIN32
        ptr=VirtualAlloc(nullptr,bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
        if(!ptr)throw std::runtime_error("VirtualAlloc failed");
        std::memcpy(ptr,code.data(),bytes);
        DWORD prev=0;
        if(!VirtualProtect(ptr,bytes,PAGE_EXECUTE_READ,&prev)){VirtualFree(ptr,0,MEM_RELEASE);ptr=nullptr;throw std::runtime_error("VirtualProtect failed");}
        FlushInstructionCache(GetCurrentProcess(),ptr,bytes);
#else
        ptr=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if(ptr==MAP_FAILED){ptr=nullptr;throw std::runtime_error("mmap failed");}
        std::memcpy(ptr,code.data(),bytes);
        if(mprotect(ptr,bytes,PROT_READ|PROT_EXEC)!=0){munmap(ptr,bytes);ptr=nullptr;throw std::runtime_error("mprotect failed");}
        __builtin___clear_cache(static_cast<char*>(ptr),static_cast<char*>(ptr)+bytes);
#endif
    }
    Executable(const Executable&)=delete; Executable& operator=(const Executable&)=delete;
    ~Executable(){
#ifdef _WIN32
        if(ptr)VirtualFree(ptr,0,MEM_RELEASE);
#else
        if(ptr)munmap(ptr,bytes);
#endif
    }
    void run(Cpu& c)const{reinterpret_cast<Func>(ptr)(&c);}
};
struct Block{std::unique_ptr<Executable> exec;unsigned count=0;size_t bytes=0;};
static Block compile(const Cpu& c,u16 pc,unsigned maxInsns=16) {
    std::vector<u8> code;
    auto emit=[&](std::initializer_list<u8> bytes){code.insert(code.end(),bytes);};
    auto int32=[&](u32 x){for(int i=0;i<4;i++)code.push_back(u8(x>>(i*8)));};
    auto int64=[&](uint64_t x){for(int i=0;i<8;i++)code.push_back(u8(x>>(i*8)));};
    // ABI: keep context in RBX; preserve nonvolatile register and align calls.
    emit({0x53});
#ifdef JIT_WINDOWS_ABI
    emit({0x48,0x89,0xcb,0x48,0x83,0xec,0x20}); // RBX=RCX, 32B shadow area
#else
    emit({0x48,0x89,0xfb}); // RBX=RDI
#endif
    unsigned n=0;
    while(n<maxInsns) {
        Decoded d=decode(c,pc);if(!d.fn)break;
#ifdef JIT_WINDOWS_ABI
        emit({0x48,0x89,0xd9,0xba});int32(d.operand);emit({0x41,0xb8});int32(d.next);
#else
        emit({0x48,0x89,0xdf,0xbe});int32(d.operand);emit({0xba});int32(d.next);
#endif
        emit({0x48,0xb8});int64(reinterpret_cast<uintptr_t>(d.fn));emit({0xff,0xd0});
        ++n;pc=u16(d.next);
        if(d.end)break;
    }
    if(!n)return {};
#ifdef JIT_WINDOWS_ABI
    emit({0x48,0x83,0xc4,0x20});
#endif
    emit({0x5b,0xc3});
    return {std::make_unique<Executable>(code),n,code.size()};
}
enum class Stop {Unsupported,Fault,Budget};
struct Runtime {
    Cpu& cpu;
    explicit Runtime(Cpu& c):cpu(c){}
    std::map<u16,Block> cache;
    uint64_t executedBlocks=0,nativeBytes=0;
    Stop run(unsigned budget) {
        while(budget--){
            if(cpu.fault)return Stop::Fault;
            auto i=cache.find(cpu.pc);
            if(i==cache.end()){
                Block b=compile(cpu,cpu.pc);
                if(!b.exec)return Stop::Unsupported;
                nativeBytes+=b.bytes;i=cache.emplace(cpu.pc,std::move(b)).first;
            }
            i->second.exec->run(cpu);++executedBlocks;
            if(cpu.fault)return Stop::Fault;
        }
        return Stop::Budget;
    }
};
static const char* stopName(Stop s){return s==Stop::Unsupported?"unsupported/unmapped instruction":s==Stop::Fault?"write to immutable memory":"block budget";}
static void require(bool b,const char* m){if(!b)throw std::runtime_error(m);}
static void selfTestV2(){
    struct Case {u8 post;u16 ext;unsigned bytes,cycles;u16 pointer,reg;bool indirect;};
    constexpr u16 base=0x4000;
    unsigned ic=0;
    auto runIndex=[&](const Case& t,unsigned reg){
        auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;
        std::vector<u8> program{0xa6,t.post};
        if(t.bytes==2)program.push_back(u8(t.ext>>8));
        if(t.bytes)program.push_back(u8(t.ext));
        program.push_back(0x02);c.load(0x8000,program);
        c.x=c.y=c.u=c.s=base;c.a=0xf8;c.b=0x81;c.cc=C|H;
        u16 target=t.indirect?u16(0x1234):t.pointer;
        if(t.indirect){c.mem[t.pointer]=u8(target>>8);c.mem[u16(t.pointer+1)]=u8(target);}
        c.mem[target]=0x6d;
        Runtime rt{c};require(rt.run(1)==Stop::Budget,"indexed stop");
        require(c.a==0x6d&&c.cc==(C|H)&&c.pc==0x8002+t.bytes&&c.cycles==4+t.cycles&&c.instructions==1,"indexed value, flags, PC and cycles");
        require(indexReg(&c,reg)==t.reg,"indexed register update");
        for(unsigned j=0;j<4;j++)if(j!=reg) require(indexReg(&c,j)==base,"unrelated register changed");
        ++ic;
    };
    for(unsigned r=0;r<4;r++){
        u8 bits=u8(r<<5);
        for(unsigned n=0;n<32;n++){
            int off=n>=16?int(n)-32:int(n);
            runIndex({u8(bits|n),0,0,1,u16(base+off),base,false},r);
        }
        // Independent expected effective addresses and timing for register-based forms.
        const Case cases[]={
            {0x80,0,0,2,base,u16(base+1),false},
            {0x81,0,0,3,base,u16(base+2),false},
            {0x82,0,0,2,u16(base-1),u16(base-1),false},
            {0x83,0,0,3,u16(base-2),u16(base-2),false},
            {0x84,0,0,0,base,base,false},
            {0x85,0,0,1,0x3f81,base,false},
            {0x86,0,0,1,0x3ff8,base,false},
            {0x88,0xf0,1,1,0x3ff0,base,false},
            {0x89,0xe123,2,4,0x2123,base,false},
            {0x8b,0,0,4,0x3881,base,false},
            {0x91,0,0,6,base,u16(base+2),true},
            {0x93,0,0,6,u16(base-2),u16(base-2),true},
            {0x94,0,0,3,base,base,true},
            {0x95,0,0,4,0x3f81,base,true},
            {0x96,0,0,4,0x3ff8,base,true},
            {0x98,0xf0,1,4,0x3ff0,base,true},
            {0x99,0xe123,2,7,0x2123,base,true},
            {0x9b,0,0,7,0x3881,base,true},
            {0x8c,0xf0,1,1,0x7ff3,base,false},
            {0x8d,0xff00,2,5,0x7f04,base,false},
            {0x9c,0xf0,1,4,0x7ff3,base,true},
            {0x9d,0xff00,2,8,0x7f04,base,true},
        };
        for(auto t:cases){t.post=u8(t.post|bits);runIndex(t,r);}
    }
    runIndex({0x9f,0x4321,2,5,0x4321,base,true},0);
    std::cout<<"PASS "<<ic<<" native indexed effective address and cycle cases\n";
    {unsigned legal=0,illegal=0;
     for(unsigned p=0;p<256;p++){
        auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0xa6,u8(p),0xaa,0xbb,0x02});
        bool expected;
        if(p<0x80)expected=true;
        else{
            unsigned mode=p&15;bool ind=(p&16)!=0;
            bool basic=(mode==1||mode==3||mode==4||mode==5||mode==6||mode==8||mode==9||mode==11||mode==12||mode==13);
            expected=basic||(!ind&&(mode==0||mode==2))||p==0x9f;
        }
        auto d=decode(c,0x8000);require(bool(d.fn)==expected,"indexed postbyte classification");
        if(expected)++legal;else ++illegal;
     }require(legal==217&&illegal==39,"postbyte count");
     std::cout<<"PASS all 256 indexed postbytes ("<<legal<<" documented, "<<illegal<<" rejected)\n";}
    {for(const auto& program:std::vector<std::vector<u8>>{{0xa6},{0xa6,0x88},{0xa6,0x89,0x12},{0xa6,0x8a}}){
        auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,program);c.x=0x1234;Runtime r{c};
        require(r.run(1)==Stop::Unsupported&&c.pc==0x8000&&c.x==0x1234&&c.instructions==0,"truncated or reserved indexed fault");
    }std::cout<<"PASS indexed truncation and reserved encodings\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0xa7,0x80,0x02});c.x=0x8000;c.a=0x55;Runtime r{c};
     require(r.run(1)==Stop::Fault&&c.x==0x8000&&c.pc==0x8000&&c.mem[0x8000]==0xa7&&c.faultAddr==0x8000,"indexed store atomic ROM rejection");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x8e,0xff,0xff,0xa6,0x80,0x02});c.mem[0xffff]=0x66;Runtime r{c};
     require(r.run(2)==Stop::Unsupported&&c.x==0&&c.a==0x66,"indexed address rollover");std::cout<<"PASS indexed fault and 16-bit address rollover\n";}
    {unsigned cases=0;
     for(bool add:{false,true}){
        auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{u8(add?0x99:0x92),0x12,0x02});auto block=compile(c,c.pc);
        for(unsigned a=0;a<256;a++)for(unsigned b=0;b<256;b++)for(unsigned carry=0;carry<2;carry++){
            c.pc=0x8000;c.a=u8(a);c.cc=u8(I|H|(carry?C:0));c.mem[0x12]=u8(b);
            block.exec->run(c);
            int raw=add?int(a+b+carry):int(a)-int(b)-int(carry);
            int signedRaw=add?sx8(u8(a))+sx8(u8(b))+int(carry):sx8(u8(a))-sx8(u8(b))-int(carry);
            u8 result=u8(raw);
            bool half=add?(a%16+b%16+carry>15):true;
            u8 flags=u8(I|(half?H:0)|(result&128?N:0)|(result==0?Z:0)|
               ((signedRaw>127||signedRaw< -128)?V:0)|((add?raw>255:raw<0)?C:0));
            require(c.a==result&&c.cc==flags&&c.pc==0x8002,"ADC/SBC arithmetic flags");++cases;
        }
     }std::cout<<"PASS "<<cases<<" native ADC/SBC combinations with carry\n";}
    {unsigned count=0;const u16 values[]={0,1,0x7f,0x80,0xff,0x100,0x7fff,0x8000,0x8001,0xfffe,0xffff};
     for(unsigned kind=0;kind<3;kind++){
        auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;
        if(kind==0)c.load(0x8000,{0xd3,0x20,0x02});else if(kind==1)c.load(0x8000,{0x93,0x20,0x02});
        else c.load(0x8000,{0x10,0x93,0x20,0x02});
        auto block=compile(c,c.pc);
        for(u16 a:values)for(u16 b:values){
            put16(&c,0,a);c.mem[0x20]=u8(b>>8);c.mem[0x21]=u8(b);c.cc=I|H;c.pc=0x8000;c.cycles=0;
            block.exec->run(c);
            int raw=kind==0?int(a)+int(b):int(a)-int(b);
            int signedRaw=kind==0?sx16(a)+sx16(b):sx16(a)-sx16(b);
            u16 v=u16(raw);u8 flags=u8(I|H|(v&0x8000?N:0)|(v==0?Z:0)|
               ((signedRaw< -32768||signedRaw>32767)?V:0)|((kind==0?raw>65535:raw<0)?C:0));
            require(get16(&c,0)==(kind==2?a:v)&&c.cc==flags&&c.pc==(kind==2?0x8003:0x8002)&&c.cycles==(kind==2?7:6),"16-bit ALU boundary case");++count;
        }
     }std::cout<<"PASS "<<count<<" native ADDD/SUBD/CMPD boundary combinations\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x8e,0x30,0x00,0x10,0xae,0x81,0x10,0x9f,0x40,0xde,0x40,0x02});
     c.mem[0x3000]=0xab;c.mem[0x3001]=0xcd;Runtime r{c};
     require(r.run(10)==Stop::Unsupported&&c.x==0x3002&&c.y==0xabcd&&c.u==0xabcd&&read16(&c,0x40)==0xabcd&&c.pc==0x800b,"16-bit load/store and prefixes");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0xcc,0x12,0x34,0xfd,0x7f,0xff,0x02});c.mem[0x7fff]=0x5a;Runtime r{c};
     require(r.run(10)==Stop::Fault&&c.pc==0x8003&&c.faultAddr==0x8000&&c.mem[0x7fff]==0x5a,"split word ROM protection");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x8e,0x12,0x34,0xbf,0xff,0xff,0x02});Runtime r{c};
     require(r.run(10)==Stop::Unsupported&&c.mem[0xffff]==0x12&&c.mem[0]==0x34,"word endian and wrap");std::cout<<"PASS 16-bit memory, prefixes, split-word ROM fault and wrap\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x8e,0x00,0x01,0x30,0x1f,0x1f,0x12,0x1e,0x89,0x02});c.a=0x11;c.b=0x22;c.cc=N|C|H;Runtime r{c};
     require(r.run(10)==Stop::Unsupported&&c.x==0&&c.y==0&&c.a==0x22&&c.b==0x11&&(c.cc&Z),"LEAX, TFR, EXG");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x1f,0x85});c.a=1;Runtime r{c};require(r.run(1)==Stop::Unsupported&&c.pc==0x8000,"invalid transfer width");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x1f,0x15,0x02,0x12,0x02});c.x=0x8003;Runtime r{c};require(r.run(10)==Stop::Unsupported&&c.pc==0x8004&&c.instructions==2,"TFR to PC block control");std::cout<<"PASS LEA, TFR/EXG, strict width and PC transfer\n";}
    {for(bool useU:{false,true}){
        auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;
        c.load(0x8000,{u8(useU?0x36:0x34),0xff,u8(useU?0x37:0x35),0xff,0x02});
        c.cc=0x91;c.a=0x12;c.b=0x34;c.dp=0x56;c.x=0x789a;c.y=0xbcde;
        c.u=useU?0x7000:0x1234;c.s=useU?0x1234:0x7000;Runtime r{c};
        require(r.run(1)==Stop::Budget,"push mask stop");
        u16& sp=useU?c.u:c.s;u16& alt=useU?c.s:c.u;
        require(sp==0x6ff4&&c.cycles==17,"stack pointer and cycle");
        const u8 expected[]={0x91,0x12,0x34,0x56,0x78,0x9a,0xbc,0xde,0x12,0x34,0x80,0x02};
        for(unsigned i=0;i<12;i++)require(c.mem[0x6ff4+i]==expected[i],"push exact stack bytes");
        c.a=c.b=c.cc=c.dp=0;c.x=c.y=alt=0;c.mem[0x6ffe]=0x80;c.mem[0x6fff]=0x04;
        require(r.run(1)==Stop::Budget&&c.pc==0x8004&&sp==0x7000&&alt==0x1234&&c.a==0x12&&c.b==0x34&&c.cc==0x91&&c.dp==0x56&&c.x==0x789a&&c.y==0xbcde&&c.cycles==34,"pull all register mask");
     }
     std::cout<<"PASS PSHS/PULS and PSHU/PULU full masks and exact byte order\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x34,0x03,0x02});c.s=0x8002;c.a=0x55;c.mem[0x7fff]=0x77;Runtime r{c};
     require(r.run(1)==Stop::Fault&&c.pc==0x8000&&c.s==0x8002&&c.mem[0x8001]==0x03&&c.mem[0x7fff]==0x77,"stack push atomic ROM fault");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x10,0x26,0x00,0x02,0x12,0x02,0x12,0x02});auto b=compile(c,c.pc);
     c.cc=0;b.exec->run(c);require(c.pc==0x8006&&c.cycles==6,"long branch taken");
     c.pc=0x8000;c.cc=Z;c.cycles=0;b.exec->run(c);require(c.pc==0x8004&&c.cycles==5,"long branch not taken");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x17,0,2,0x02,0x12,0x86,0x44,0x39});c.s=0x7000;Runtime r{c};
     require(r.run(10)==Stop::Unsupported&&c.pc==0x8003&&c.a==0x44&&c.s==0x7000&&c.cycles==16,"LBSR/RTS");}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0xad,0x84,0x02,0x12,0x86,0x44,0x39});c.s=0x7000;c.x=0x8004;Runtime r{c};
     require(r.run(10)==Stop::Unsupported&&c.pc==0x8002&&c.a==0x44&&c.s==0x7000&&c.cycles==14,"indexed JSR/RTS");
     std::cout<<"PASS long branch timing, relative call and indexed call\n";}
}

static void selfTest(){
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0xc6,5,0x86,0,0x8b,3,0x5a,0x26,0xfb,0xb7,0x20,0,0x12,0x02});Runtime r{c};
     require(r.run(100)==Stop::Unsupported,"loop stop");require(c.a==15&&c.b==0&&c.mem[0x2000]==15&&c.pc==0x800d,"loop state");
     require(c.instructions==19&&c.cycles==46,"loop timing");std::cout<<"PASS native loop, RAM write, flags, cycles, precise unsupported PC: "<<r.executedBlocks<<" blocks, "<<r.nativeBytes<<" x64 bytes\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x9b,0x12,0x02});Block b=compile(c,c.pc);unsigned cases=0;
     for(unsigned a=0;a<256;a++)for(unsigned v=0;v<256;v++){
       c.pc=0x8000;c.dp=0;c.a=u8(a);c.cc=I|F|E;c.mem[0x12]=u8(v);
       b.exec->run(c);unsigned sum=a+v;u8 result=u8(sum);
       int sa=a<128?int(a):int(a)-256,sb=v<128?int(v):int(v)-256;
       u8 flags=u8(I|F|E|((a%16+v%16>15)?H:0)|(result>=128?N:0)|(result==0?Z:0)|((sa+sb>127||sa+sb< -128)?V:0)|(sum>255?C:0));
       require(c.a==result&&c.cc==flags&&c.pc==0x8002,"ADD flags");++cases;
     }std::cout<<"PASS "<<cases<<" native ADD combinations\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x91,0x12,0x02});Block b=compile(c,c.pc);unsigned cases=0;
     for(unsigned a=0;a<256;a++)for(unsigned v=0;v<256;v++){
       c.pc=0x8000;c.a=u8(a);c.cc=I|H;c.mem[0x12]=u8(v);b.exec->run(c);
       u8 result=u8(a-v);int sa=a<128?int(a):int(a)-256,sb=v<128?int(v):int(v)-256;
       u8 expected=u8(I|H|(result>=128?N:0)|(result==0?Z:0)|((sa-sb>127||sa-sb< -128)?V:0)|(a<v?C:0));
       require(c.a==a&&c.cc==expected&&c.pc==0x8002,"CMP flags");++cases;
     }std::cout<<"PASS "<<cases<<" native CMP combinations\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x10,0xce,0x70,0x00,0xbd,0x80,0x09,0x02,0x12,0x86,0x42,0x39});Runtime r{c};
     require(r.run(100)==Stop::Unsupported&&c.a==0x42&&c.pc==0x8007&&c.s==0x7000,"JSR/RTS");require(c.mem[0x6ffe]==0x80&&c.mem[0x6fff]==0x07,"stack byte order");std::cout<<"PASS native call/return, stack byte order\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x86,0xaa,0x97,0x20,0xb6,0x33,0x20,0x02});c.dp=0x33;Runtime r{c};
     require(r.run(100)==Stop::Unsupported&&c.a==0xaa&&c.mem[0x3320]==0xaa&&c.pc==0x8007,"direct/extended memory");std::cout<<"PASS direct-page and extended memory\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x86,0xaa,0xb7,0x80,0x00,0x12});Runtime r{c};
     require(r.run(100)==Stop::Fault&&c.pc==0x8002&&c.mem[0x8000]==0x86&&c.faultAddr==0x8000,"ROM protection");std::cout<<"PASS immutable ROM fault\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x12,0x86});Runtime r{c};require(r.run(100)==Stop::Unsupported&&c.pc==0x8001&&c.instructions==1,"truncated operand");std::cout<<"PASS truncated instruction\n";}
    {auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{0x20,0xfe});Runtime r{c};require(r.run(50)==Stop::Budget&&c.pc==0x8000&&r.cache.size()==1&&c.instructions==50,"budget and block reuse");std::cout<<"PASS block budget and cache reuse\n";}
    {unsigned cases=0;
     for(unsigned cond=0;cond<16;cond++){
        auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(0x8000,{u8(0x20+cond),2,0x02,0x12,0x02});Block b=compile(c,c.pc);
        for(unsigned cc=0;cc<256;cc++){
           c.pc=0x8000;c.cc=u8(cc);c.cycles=0;c.instructions=0;b.exec->run(c);
           const bool neg=cc&N, zero=cc&Z, over=cc&V, carry=cc&C;
           bool expected[]={true,false,!(carry||zero),carry||zero,!carry,carry,!zero,zero,!over,over,!neg,neg,!(neg^over),bool(neg^over),!(zero||(neg^over)),zero||bool(neg^over)};
           require(c.pc==(expected[cond]?0x8004:0x8002)&&c.cc==cc&&c.cycles==3&&c.instructions==1,"branch condition");
           ++cases;
        }
     }std::cout<<"PASS "<<cases<<" native branch condition combinations\n";}
    selfTestV2();
    std::cout<<"ALL TESTS PASS - Retro6809Recomp v0.2\n";
}
constexpr int width=256,height=240;
static std::vector<u32> pattern() {
    std::vector<u32> p(size_t(width)*height, 0);
    constexpr u32 colors[]={0xffffff,0xffff00,0x00ffff,0x00ff00,0xff00ff,0xff0000,0x0000ff,0x000000};
    for(int y=0;y<height;y++)for(int x=0;x<width;x++){
        u32 v=0;
        if(y<80)v=colors[x/32];
        else if(y<160)v=((x&1)^(y&1))?0xffffff:0;
        else {unsigned g=unsigned(x);v=(g<<16)|(g<<8)|g;}
        if(x==0||x==width-1||y==0||y==height-1)v=0x00ff00;
        p[y*width+x]=v;
    }return p;
}
static void writePattern(const char* filename) {
    std::ofstream out(filename,std::ios::binary);if(!out)throw std::runtime_error("cannot open pattern output");
    out<<"P6\n"<<width<<" "<<height<<"\n255\n";
    for(u32 p:pattern()){char rgb[]={char(p>>16),char(p>>8),char(p)};out.write(rgb,3);}
    if(!out)throw std::runtime_error("pattern write failed");
}
static void timing(){
    std::printf("Reference timing: 256 x 240 visible, 384 x 272 total, 6.000 MHz pixel clock\nHorizontal: %.3f kHz, vertical: %.6f Hz\n",6000.0/384.0,6000000.0/(384.0*272.0));
    std::puts("Host output modes do not automatically reproduce the physical CRT timing.");
}
#ifdef _WIN32
static LRESULT CALLBACK wndproc(HWND h,UINT m,WPARAM w,LPARAM l) {
    if(m==WM_KEYDOWN&&w==VK_ESCAPE){DestroyWindow(h);return 0;}
    if(m==WM_PAINT){
        PAINTSTRUCT ps;HDC dc=BeginPaint(h,&ps);RECT r;GetClientRect(h,&r);
        FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        int scale=std::max(1,std::min(int(r.right)/width,int(r.bottom)/height));
        int dw=width*scale,dh=height*scale;
        BITMAPINFO b{};b.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        b.bmiHeader.biWidth=width;b.bmiHeader.biHeight=-height;b.bmiHeader.biPlanes=1;
        b.bmiHeader.biBitCount=32;b.bmiHeader.biCompression=BI_RGB;
        const auto pix=pattern();SetStretchBltMode(dc,COLORONCOLOR);
        StretchDIBits(dc,(r.right-dw)/2,(r.bottom-dh)/2,dw,dh,0,0,width,height,pix.data(),&b,DIB_RGB_COLORS,SRCCOPY);
        EndPaint(h,&ps);return 0;
    }
    if(m==WM_DESTROY){PostQuitMessage(0);return 0;}
    return DefWindowProcA(h,m,w,l);
}
static void listModes(){
    DEVMODEA m{};m.dmSize=sizeof(m);
    unsigned count=0;
    for(DWORD i=0;EnumDisplaySettingsA(nullptr,i,&m);++i){
        if(m.dmPelsHeight==240){std::cout<<m.dmPelsWidth<<"x"<<m.dmPelsHeight<<" @ "<<m.dmDisplayFrequency<<" Hz ("<<m.dmBitsPerPel<<" bpp)\n";++count;}
        m={};m.dmSize=sizeof(m);
    }
    if(!count)std::cout<<"No exposed 240-line desktop modes. Install/configure a compatible mode separately.\n";
}
static void window(bool fullscreen){
    HINSTANCE inst=GetModuleHandleA(nullptr);WNDCLASSA wc{};
    wc.lpfnWndProc=wndproc;wc.hInstance=inst;wc.lpszClassName="RecompTest01";wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    if(!RegisterClassA(&wc))throw std::runtime_error("RegisterClass failed");
    DWORD style=fullscreen?WS_POPUP:WS_OVERLAPPEDWINDOW;
    RECT rect{0,0,768,720};
    if(!fullscreen)AdjustWindowRect(&rect,style,FALSE);
    HWND h=CreateWindowA(wc.lpszClassName,"Retro6809 video test - ESC",style,
        fullscreen?0:CW_USEDEFAULT,fullscreen?0:CW_USEDEFAULT,
        fullscreen?GetSystemMetrics(SM_CXSCREEN):rect.right-rect.left,
        fullscreen?GetSystemMetrics(SM_CYSCREEN):rect.bottom-rect.top,nullptr,nullptr,inst,nullptr);
    if(!h)throw std::runtime_error("CreateWindow failed");
    ShowWindow(h,SW_SHOW);MSG msg;
    while(GetMessageA(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageA(&msg);}
}
#endif
int main(int argc,char** argv){
    try{
        std::string action=argc>1?argv[1]:"--selftest";
        if(action=="--version"){std::cout<<"Retro6809Recomp v0.2\n";return 0;}
        if(action=="--selftest"){selfTest();timing();return 0;}
        if(action=="--timing"){timing();return 0;}
        if(action=="--pattern"&&argc==3){writePattern(argv[2]);return 0;}
#ifdef _WIN32
        if(action=="--modes"){listModes();return 0;}
        if(action=="--window"||action=="--fullscreen"){window(action=="--fullscreen");return 0;}
#endif
        if(action=="--probe"&&argc>=4&&argc<=6){
            std::ifstream in(argv[2],std::ios::binary);if(!in)throw std::runtime_error("no raw binary");
            std::vector<u8> data((std::istreambuf_iterator<char>(in)),{});
            auto base=std::stoul(argv[3],nullptr,0);if(base>65535)throw std::runtime_error("base > 0xffff");
            auto cpu=std::make_unique<Cpu>();Cpu& c=*cpu;c.load(u16(base),data);
            if(argc>=5){auto pc=std::stoul(argv[4],nullptr,0);if(pc>65535)throw std::runtime_error("invalid pc");c.pc=u16(pc);}
            unsigned budget=argc>=6?unsigned(std::stoul(argv[5],nullptr,0)):100;
            Runtime rt{c};auto stop=rt.run(budget);
            std::printf("stop=%s pc=%04x A=%02x B=%02x CC=%02x X=%04x S=%04x U=%04x Y=%04x DP=%02x\n",stopName(stop),unsigned(c.pc),unsigned(c.a),unsigned(c.b),unsigned(c.cc),unsigned(c.x),unsigned(c.s),unsigned(c.u),unsigned(c.y),unsigned(c.dp));
            std::cout<<"instructions="<<c.instructions<<" cycles="<<c.cycles<<" native_blocks="<<rt.executedBlocks<<" cached_blocks="<<rt.cache.size()<<" native_bytes="<<rt.nativeBytes<<"\n";
            if(c.fault)std::printf("fault_address=%04x\n",unsigned(c.faultAddr));
            return 0;
        }
        std::cerr<<"Options: --version | --selftest | --timing | --pattern output.ppm | --probe raw.bin base [pc] [block_budget]\n";
#ifdef _WIN32
        std::cerr<<"Windows: --modes | --window | --fullscreen (current desktop mode only)\n";
#endif
        return 2;
    }catch(const std::exception& e){std::cerr<<"ERROR: "<<e.what()<<"\n";return 1;}
}
