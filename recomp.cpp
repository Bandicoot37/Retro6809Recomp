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
enum class Mode{Imm,Direct,Extended};
template<Mode M> static u16 addr(Cpu* c,u32 o) {
    if constexpr(M==Mode::Direct) return u16((u16(c->dp)<<8)|u8(o));
    return u16(o);
}
template<Mode M> static u8 val(Cpu* c,u32 o) {
    if constexpr(M==Mode::Imm) return u8(o);
    return c->mem[addr<M>(c,o)];
}
enum class Alu{Load,Store,Add,Sub,Cmp,And,Or,Eor,Bit};
template<bool B,Alu A,Mode M,unsigned Cy> static void JIT_ABI alu(Cpu* c,u32 o,u32 next) {
    u8& r=B?c->b:c->a;
    if constexpr(A==Alu::Store) {
        c->write(addr<M>(c,o),r); if(c->fault) return; nz8(c,r);
    } else {
        u8 v=val<M>(c,o);
        if constexpr(A==Alu::Load){r=v;nz8(c,r);}
        if constexpr(A==Alu::Add) add8(c,r,v);
        if constexpr(A==Alu::Sub) r=sub8(c,r,v);
        if constexpr(A==Alu::Cmp) (void)sub8(c,r,v);
        if constexpr(A==Alu::And){r&=v;nz8(c,r);}
        if constexpr(A==Alu::Or){r|=v;nz8(c,r);}
        if constexpr(A==Alu::Eor){r^=v;nz8(c,r);}
        if constexpr(A==Alu::Bit) nz8(c,u8(r&v));
    }
    tick(c,next,Cy);
}
template<bool B,int Kind> static void JIT_ABI unary(Cpu* c,u32,u32 next) {
    u8& r=B?c->b:c->a; u8 old=r;
    if constexpr(Kind==0){r=u8(r+1);nz8(c,r);if(old==127)c->cc|=V;}
    if constexpr(Kind==1){r=u8(r-1);nz8(c,r);if(old==128)c->cc|=V;}
    if constexpr(Kind==2){r=0;nz8(c,r);c->cc&=~C;}
    if constexpr(Kind==3){nz8(c,r);}
    tick(c,next,2);
}
template<int Reg,unsigned Cy> static void JIT_ABI ld16(Cpu* c,u32 o,u32 next) {
    u16 v=u16(o);
    if constexpr(Reg==0){c->a=u8(v>>8);c->b=u8(v);}
    if constexpr(Reg==1)c->x=v;
    if constexpr(Reg==2)c->y=v;
    if constexpr(Reg==3)c->u=v;
    if constexpr(Reg==4)c->s=v;
    nz16(c,v); tick(c,next,Cy);
}
static void JIT_ABI nop(Cpu* c,u32,u32 next){tick(c,next,2);}
template<bool Or> static void JIT_ABI ccop(Cpu* c,u32 o,u32 next){
    if constexpr(Or)c->cc|=u8(o);else c->cc&=u8(o);tick(c,next,3);
}
template<unsigned Cond> static bool condition(u8 cc) {
    const bool n=cc&N,z=cc&Z,v=cc&V,carry=cc&C;
    if constexpr(Cond==0)return true;
    if constexpr(Cond==1)return false;
    if constexpr(Cond==2)return !carry&&!z;
    if constexpr(Cond==3)return carry||z;
    if constexpr(Cond==4)return !carry;
    if constexpr(Cond==5)return carry;
    if constexpr(Cond==6)return !z;
    if constexpr(Cond==7)return z;
    if constexpr(Cond==8)return !v;
    if constexpr(Cond==9)return v;
    if constexpr(Cond==10)return !n;
    if constexpr(Cond==11)return n;
    if constexpr(Cond==12)return n==v;
    if constexpr(Cond==13)return n!=v;
    if constexpr(Cond==14)return !z&&n==v;
    if constexpr(Cond==15)return z||n!=v;
    return false;
}
template<unsigned Cond> static void JIT_ABI branch(Cpu* c,u32 o,u32 next){
    tick(c,condition<Cond>(c->cc)?o:next,3);
}
static void JIT_ABI jump(Cpu* c,u32 o,u32){tick(c,o,3);}
static bool push16(Cpu* c,u16 value){
    u16 lo=u16(c->s-1), hi=u16(c->s-2);
    if(c->code(lo)||c->code(hi)){c->fault=true;c->faultAddr=c->code(lo)?lo:hi;return false;}
    c->mem[lo]=u8(value);c->mem[hi]=u8(value>>8);c->s=hi;return true;
}
static void JIT_ABI jsr(Cpu* c,u32 o,u32 next){if(push16(c,u16(next)))tick(c,o,8);}
static void JIT_ABI bsr(Cpu* c,u32 o,u32 next){if(push16(c,u16(next)))tick(c,o,7);}
static void JIT_ABI rts(Cpu* c,u32,u32){
    u16 target=u16((u16(c->mem[c->s])<<8)|c->mem[u16(c->s+1)]);
    c->s=u16(c->s+2);tick(c,target,5);
}

using Op=void(JIT_ABI *)(Cpu*,u32,u32);
struct Decoded {Op fn=nullptr; u32 operand=0,next=0; bool end=false;};
template<bool B,Mode M,unsigned Cy> static Op decodeAlu(unsigned low) {
    switch(low){
        case 0:return &alu<B,Alu::Sub,M,Cy>;
        case 1:return &alu<B,Alu::Cmp,M,Cy>;
        case 4:return &alu<B,Alu::And,M,Cy>;
        case 5:return &alu<B,Alu::Bit,M,Cy>;
        case 6:return &alu<B,Alu::Load,M,Cy>;
        case 7:if constexpr(M!=Mode::Imm)return &alu<B,Alu::Store,M,Cy>; else return nullptr;
        case 8:return &alu<B,Alu::Eor,M,Cy>;
        case 10:return &alu<B,Alu::Or,M,Cy>;
        case 11:return &alu<B,Alu::Add,M,Cy>;
        default:return nullptr;
    }
}
static const Op branches[]={branch<0>,branch<1>,branch<2>,branch<3>,branch<4>,branch<5>,branch<6>,branch<7>,branch<8>,branch<9>,branch<10>,branch<11>,branch<12>,branch<13>,branch<14>,branch<15>};
static Decoded decode(const Cpu& c,u16 start) {
    u32 p=start;
    auto get=[&]()->u8{
        if(p>=65536 || p<c.romStart || p>=c.romEnd)throw std::runtime_error("truncated/unmapped code");
        return c.mem[p++];
    };
    auto word=[&]()->u16{u16 h=get();return u16((h<<8)|get());};
    try {
        u8 op=get(); Decoded d;
        auto imm=[&](Op fn){d.fn=fn;d.operand=get();};
        auto w=[&](Op fn){d.fn=fn;d.operand=word();};
        if(op>=0x20&&op<=0x2f){int8_t off=int8_t(get());d.fn=branches[op&15];d.operand=u16(p+off);d.end=true;}
        else if(op==0x10){
            switch(get()){
                case 0x8e:w(ld16<2,4>);break;
                case 0xce:w(ld16<4,4>);break;
                default:break;
            }
        }
        else switch(op){
            case 0x12:d.fn=nop;break;
            case 0x1a:imm(ccop<true>);break;
            case 0x1c:imm(ccop<false>);break;
            case 0x39:d.fn=rts;d.end=true;break;
            case 0x4c:d.fn=unary<false,0>;break;case 0x5c:d.fn=unary<true,0>;break;
            case 0x4a:d.fn=unary<false,1>;break;case 0x5a:d.fn=unary<true,1>;break;
            case 0x4f:d.fn=unary<false,2>;break;case 0x5f:d.fn=unary<true,2>;break;
            case 0x4d:d.fn=unary<false,3>;break;case 0x5d:d.fn=unary<true,3>;break;
            case 0x7e:w(jump);d.end=true;break;
            case 0xbd:w(jsr);d.end=true;break;
            case 0x8d:{int8_t off=int8_t(get());d.fn=bsr;d.operand=u16(p+off);d.end=true;break;}
            case 0xcc:w(ld16<0,3>);break;
            case 0x8e:w(ld16<1,3>);break;
            case 0xce:w(ld16<3,3>);break;
            default:{
                unsigned top=op>>4,low=op&15;
                if(top==8||top==12){d.fn=top==8?decodeAlu<false,Mode::Imm,2>(low):decodeAlu<true,Mode::Imm,2>(low);if(d.fn)d.operand=get();}
                else if(top==9||top==13){d.fn=top==9?decodeAlu<false,Mode::Direct,4>(low):decodeAlu<true,Mode::Direct,4>(low);if(d.fn)d.operand=get();}
                else if(top==11||top==15){d.fn=top==11?decodeAlu<false,Mode::Extended,5>(low):decodeAlu<true,Mode::Extended,5>(low);if(d.fn)d.operand=word();}
                if(low==7)d.end=true; // stop on stores, including faults
            }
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
static void selfTest(){
    {Cpu c;c.load(0x8000,{0xc6,5,0x86,0,0x8b,3,0x5a,0x26,0xfb,0xb7,0x20,0,0x12,0x02});Runtime r{c};
     require(r.run(100)==Stop::Unsupported,"loop stop");require(c.a==15&&c.b==0&&c.mem[0x2000]==15&&c.pc==0x800d,"loop state");
     require(c.instructions==19&&c.cycles==46,"loop timing");std::cout<<"PASS native loop, RAM write, flags, cycles, precise unsupported PC: "<<r.executedBlocks<<" blocks, "<<r.nativeBytes<<" x64 bytes\n";}
    {Cpu c;c.load(0x8000,{0x9b,0x12,0x02});Block b=compile(c,c.pc);unsigned cases=0;
     for(unsigned a=0;a<256;a++)for(unsigned v=0;v<256;v++){
       c.pc=0x8000;c.dp=0;c.a=u8(a);c.cc=I|F|E;c.mem[0x12]=u8(v);
       b.exec->run(c);unsigned sum=a+v;u8 result=u8(sum);
       int sa=a<128?int(a):int(a)-256,sb=v<128?int(v):int(v)-256;
       u8 flags=u8(I|F|E|((a%16+v%16>15)?H:0)|(result>=128?N:0)|(result==0?Z:0)|((sa+sb>127||sa+sb< -128)?V:0)|(sum>255?C:0));
       require(c.a==result&&c.cc==flags&&c.pc==0x8002,"ADD flags");++cases;
     }std::cout<<"PASS "<<cases<<" native ADD combinations\n";}
    {Cpu c;c.load(0x8000,{0x91,0x12,0x02});Block b=compile(c,c.pc);unsigned cases=0;
     for(unsigned a=0;a<256;a++)for(unsigned v=0;v<256;v++){
       c.pc=0x8000;c.a=u8(a);c.cc=I|H;c.mem[0x12]=u8(v);b.exec->run(c);
       u8 result=u8(a-v);int sa=a<128?int(a):int(a)-256,sb=v<128?int(v):int(v)-256;
       u8 expected=u8(I|H|(result>=128?N:0)|(result==0?Z:0)|((sa-sb>127||sa-sb< -128)?V:0)|(a<v?C:0));
       require(c.a==a&&c.cc==expected&&c.pc==0x8002,"CMP flags");++cases;
     }std::cout<<"PASS "<<cases<<" native CMP combinations\n";}
    {Cpu c;c.load(0x8000,{0x10,0xce,0x70,0x00,0xbd,0x80,0x09,0x02,0x12,0x86,0x42,0x39});Runtime r{c};
     require(r.run(100)==Stop::Unsupported&&c.a==0x42&&c.pc==0x8007&&c.s==0x7000,"JSR/RTS");require(c.mem[0x6ffe]==0x80&&c.mem[0x6fff]==0x07,"stack byte order");std::cout<<"PASS native call/return, stack byte order\n";}
    {Cpu c;c.load(0x8000,{0x86,0xaa,0x97,0x20,0xb6,0x33,0x20,0x02});c.dp=0x33;Runtime r{c};
     require(r.run(100)==Stop::Unsupported&&c.a==0xaa&&c.mem[0x3320]==0xaa&&c.pc==0x8007,"direct/extended memory");std::cout<<"PASS direct-page and extended memory\n";}
    {Cpu c;c.load(0x8000,{0x86,0xaa,0xb7,0x80,0x00,0x12});Runtime r{c};
     require(r.run(100)==Stop::Fault&&c.pc==0x8002&&c.mem[0x8000]==0x86&&c.faultAddr==0x8000,"ROM protection");std::cout<<"PASS immutable ROM fault\n";}
    {Cpu c;c.load(0x8000,{0x12,0x86});Runtime r{c};require(r.run(100)==Stop::Unsupported&&c.pc==0x8001&&c.instructions==1,"truncated operand");std::cout<<"PASS truncated instruction\n";}
    {Cpu c;c.load(0x8000,{0x20,0xfe});Runtime r{c};require(r.run(50)==Stop::Budget&&c.pc==0x8000&&r.cache.size()==1&&c.instructions==50,"budget and block reuse");std::cout<<"PASS block budget and cache reuse\n";}
    {unsigned cases=0;
     for(unsigned cond=0;cond<16;cond++){
        Cpu c;c.load(0x8000,{u8(0x20+cond),2,0x02,0x12,0x02});Block b=compile(c,c.pc);
        for(unsigned cc=0;cc<256;cc++){
           c.pc=0x8000;c.cc=u8(cc);c.cycles=0;c.instructions=0;b.exec->run(c);
           const bool neg=cc&N, zero=cc&Z, over=cc&V, carry=cc&C;
           bool expected[]={true,false,!(carry||zero),carry||zero,!carry,carry,!zero,zero,!over,over,!neg,neg,!(neg^over),bool(neg^over),!(zero||(neg^over)),zero||bool(neg^over)};
           require(c.pc==(expected[cond]?0x8004:0x8002)&&c.cc==cc&&c.cycles==3&&c.instructions==1,"branch condition");
           ++cases;
        }
     }std::cout<<"PASS "<<cases<<" native branch condition combinations\n";}
    std::cout<<"ALL TESTS PASS\n";
}
constexpr int width=256,height=240;
static std::array<u32,width*height> pattern() {
    std::array<u32,width*height> p{};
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
            Cpu c;c.load(u16(base),data);
            if(argc>=5){auto pc=std::stoul(argv[4],nullptr,0);if(pc>65535)throw std::runtime_error("invalid pc");c.pc=u16(pc);}
            unsigned budget=argc>=6?unsigned(std::stoul(argv[5],nullptr,0)):100;
            Runtime rt{c};auto stop=rt.run(budget);
            std::printf("stop=%s pc=%04x A=%02x B=%02x CC=%02x X=%04x S=%04x U=%04x Y=%04x DP=%02x\n",stopName(stop),unsigned(c.pc),unsigned(c.a),unsigned(c.b),unsigned(c.cc),unsigned(c.x),unsigned(c.s),unsigned(c.u),unsigned(c.y),unsigned(c.dp));
            std::cout<<"instructions="<<c.instructions<<" cycles="<<c.cycles<<" native_blocks="<<rt.executedBlocks<<" cached_blocks="<<rt.cache.size()<<" native_bytes="<<rt.nativeBytes<<"\n";
            if(c.fault)std::printf("fault_address=%04x\n",unsigned(c.faultAddr));
            return 0;
        }
        std::cerr<<"Options: --selftest | --timing | --pattern output.ppm | --probe raw.bin base [pc] [block_budget]\n";
#ifdef _WIN32
        std::cerr<<"Windows: --modes | --window | --fullscreen (current desktop mode only)\n";
#endif
        return 2;
    }catch(const std::exception& e){std::cerr<<"ERROR: "<<e.what()<<"\n";return 1;}
}
