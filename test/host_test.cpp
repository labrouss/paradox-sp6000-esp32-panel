#include <stdio.h>
#include <string.h>
#include "../src/protocol.h"
#include "../src/crypto_util.h"
using namespace px;
static void hex(const char* n, const uint8_t* f){ printf("%s ", n); for(size_t i=0;i<FRAME;i++) printf("%02x", f[i]); printf("\n"); }
int main(){
  uint8_t f[FRAME];
  buildInitiate(f); hex("initiate", f);
  buildStart(f); hex("start", f);
  uint8_t r[FRAME]={0}; r[0]=0x00; r[4]=22; r[5]=5; r[6]=18; r[7]=3; r[8]=0x12; r[9]=0x34; r[36]=checksum(r,36);
  uint16_t pw; parsePcPassword("0000",&pw); buildInitialize(f,r,pw); hex("init0000", f);
  parsePcPassword("1a2B",&pw); buildInitialize(f,r,pw); hex("init1a2b", f);
  buildReadEeprom(f,0x0310); hex("eeprom0310", f);
  buildReadStatus(f,1); hex("status1", f);
  buildAction(f,ACT_FULL_ARM,0); hex("arm_p1", f);
  buildAction(f,ACT_BYPASS_TOGGLE,4); hex("bypass_z5", f);
  buildSetTime(f,2026,12,15,14,59); hex("settime", f);
  buildClose(f); hex("close", f);
  // status decode check on pseudo-random block
  uint8_t d[32]; for(int i=0;i<32;i++) d[i]=(uint8_t)(i*37+11); d[5]=20;d[6]=26;d[7]=12;d[8]=15;d[9]=14;d[10]=59;
  StatusSnapshot s; memset(&s,0,sizeof s);
  parseStatusBlock(0,d,&s); parseStatusBlock(1,d,&s);
  printf("b0 vdc=%.1f bat=%.1f dc=%.1f open=%08x tamper=%08x fire=%08x\n", s.vdc,s.battery,s.dc,s.zoneOpen,s.zoneTamper,s.zoneFire);
  for(int i=0;i<2;i++){auto&p=s.part[i]; printf("p%d arm=%d stay=%d sleep=%d alarm=%d entry=%d exit=%d ready=%d\n",i+1,p.arm,p.stay,p.sleep,p.alarm,p.entryDelay,p.exitDelay,p.ready);}
  // TOTP RFC 6238 SHA1 vectors (8 digits -> compare last 6)
  const uint8_t* key=(const uint8_t*)"12345678901234567890";
  uint64_t T[]={59,1111111109ULL,1111111111ULL,1234567890ULL,2000000000ULL,20000000000ULL};
  for(auto t:T) printf("totp %llu %06u\n",(unsigned long long)t,hotp(key,20,t/30));
  int64_t last=-1; uint32_t c=hotp(key,20,1234567890ULL/30);
  bool first = totpVerify(key,20,1234567890ULL,c,&last);
  bool replay = totpVerify(key,20,1234567890ULL,c,&last);
  bool wrong = totpVerify(key,20,1234567890ULL+60,(c+1)%1000000,&last);
  printf("verify=%d replay_rejected=%d wrong_rejected=%d\n", first, !replay, !wrong);
  std::string b=base32Encode(key,20); uint8_t back[32]; int n=base32Decode(b.c_str(),back,32);
  printf("b32 %s roundtrip=%d\n", b.c_str(), n==20 && !memcmp(back,key,20));
  uint8_t h[20]; sha1((const uint8_t*)"abc",3,h); printf("sha1abc %s\n", toHex(h,20).c_str());
}
