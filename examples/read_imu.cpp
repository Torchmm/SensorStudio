// C++17 smoke reader for our trusted fixtures. Use a full verifier for untrusted files.
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
using Byte = unsigned char;
using U = std::uint64_t;
static U le(const Byte* p, unsigned n=8) {
    U v=0;
    while(n) v=(v<<8)|p[--n];
    return v;
}
template<class T> T value(const Byte* p) {
    static_assert(sizeof(T)==8);
    U raw=le(p);
    T v;
    std::memcpy(&v,&raw,8);
    return v;
}
static std::uint32_t update(std::uint32_t c,const Byte* p, U n) {
    while(n--) {
        c^=*p++;
        for(int j=0;j<8;++j) c=(c>>1)^((c&1)?0xedb88320U:0U);
    }
    return c;
}
static void check(bool ok) {if(!ok) throw std::runtime_error("Invalid SlamBin or missing imu0");}
int main(int argc,char**argv) try {
    static_assert(std::numeric_limits<double>::is_iec559);
    if(argc!=2) {std::cerr<<"read_imu <fixture.sbin>\n";return 2;}
    std::ifstream in(argv[1],std::ios::binary|std::ios::ate);
    in.exceptions(std::ios::failbit|std::ios::badbit);
    U size=in.tellg();
    check(size>=88);
    auto read=[&](auto& a){in.read(reinterpret_cast<char*>(a.data()),a.size());return a.data();};
    std::array<Byte,64> head;
    std::array<Byte,24> tail;
    std::array<Byte,128> dir;
    in.seekg(size-24);
    auto f=read(tail);
    check(!std::memcmp(f,"SBINEND",8)&&le(f+8)==size&&~update(~0U,f,20)==le(f+20,4));
    in.seekg(0);
    auto h=read(head);
    check(!std::memcmp(h,"SLAMBIN",8)&&(le(h+8,4)==65537||le(h+8,4)==131073)&&le(h+12)==64&&~update(~0U,h,60)==le(h+60,4));
    U count=le(h+20,4);
    check(le(h+24)==64&&le(h+32)==128*count&&128*count<=size-88);
    U start=0,n=0,expected=0;
    std::uint32_t c=~0U;
    for(U i=0;i<count;++i){
        auto d=read(dir);
        c=update(c,d,128);
        if(std::memcmp(d,"imu0",5)) continue;
        check(!start&&le(d+32)==1);
        n=le(d+40);
        start=le(d+80); // Source rows point into either contiguous or interleaved data.
        check(start>=64+128*count&&start<=size-24&&n<=(size-24-start)/64&&le(d+72)==56*n);
        expected=le(d+108,4);
    }
    check(start&&n&&~c==le(h+56,4));
    std::array<Byte,64> index;
    std::array<Byte,56> row;
    c=~0U;
    std::int64_t first=0,last=0;
    double ax=0;
    for(U i=0;i<n;++i){
        in.seekg(start+64*i);
        auto r=read(index);
        auto offset=le(r+32);
        check(le(r+40)==56&&offset<=size-24-56);
        in.seekg(offset);
        auto p=read(row);
        check(~update(~0U,p,56)==le(r+52,4)&&le(p)==le(r+8));
        c=update(c,p,56);
        last=value<std::int64_t>(p);
        if(!i){first=last;ax=value<double>(p+8);}
        // ax, ay, az, gx, gy, gz are at offsets 8, 16, 24, 32, 40, 48.
    }
    check(~c==expected);
    std::cout<<"imu0 rows="<<n<<" first_ns="<<first<<" last_ns="<<last<<" first_ax="<<ax<<"\n";
} catch(const std::exception& e) {std::cerr<<e.what()<<"\n";return 1;}
