#pragma once
#include <openssl/pem.h>
#include <openssl/sha.h>
#include <cassert>
#include <functional>
#include <string>
#include <vector>
#include <fstream>
#include <cstring>
#include <algorithm>
#include "FirmwareBoardTag.h"
using namespace std;
#define LOG_ERR(...)
#define LOG_INF(...)
using mbedtls_sha256_context=SHA256_CTX;
void mbedtls_sha256_init(SHA256_CTX*){}
void mbedtls_sha256_free(SHA256_CTX*){}
int mbedtls_sha256_starts(SHA256_CTX* h,int){return SHA256_Init(h)!=1;}
int mbedtls_sha256_update(SHA256_CTX* h,const unsigned char* d,size_t n){return SHA256_Update(h,d,n)!=1;}
int mbedtls_sha256_finish(SHA256_CTX* h,unsigned char* d){return SHA256_Final(d,h)!=1;}
int mbedtls_sha256(const unsigned char* b,size_t n,unsigned char* d,int){return SHA256(b,n,d)==nullptr;}
using mbedtls_pk_context=EVP_PKEY*;
void mbedtls_pk_init(EVP_PKEY** k){*k=nullptr;}
void mbedtls_pk_free(EVP_PKEY**k){EVP_PKEY_free(*k);}
int mbedtls_pk_parse_public_key(EVP_PKEY**k,const unsigned char* p,size_t n){
 auto* b=BIO_new_mem_buf(p,n);*k=PEM_read_bio_PUBKEY(b,0,0,0);BIO_free(b);return !*k;
}
#define MBEDTLS_MD_SHA256 1
int mbedtls_pk_verify(EVP_PKEY** k,int,const unsigned char* d,size_t dl,const unsigned char* sig,size_t n){
 auto* ctx=EVP_PKEY_CTX_new(*k,nullptr);assert(EVP_PKEY_verify_init(ctx)>0);
 assert(EVP_PKEY_CTX_set_signature_md(ctx,EVP_sha256())>0);
 int r=EVP_PKEY_verify(ctx,sig,n,d,dl);EVP_PKEY_CTX_free(ctx);return r!=1;
}
struct WifiPowerSaveGuard {};
using Bytes=vector<uint8_t>;
Bytes manifest, image, written;
string fault;
bool started, switched, aborted;
using esp_ota_handle_t=unsigned;
using esp_err_t=int;
const int ESP_OK=0;
struct esp_partition_t {size_t size;} slot{0x640000};
const esp_partition_t* esp_ota_get_next_update_partition(void*){return fault=="slot"?nullptr:&slot;}
int esp_ota_begin(const esp_partition_t* s,size_t n,unsigned* h){
 assert(s==&slot && n<=slot.size); if(fault=="begin")return 1;
 *h=88;started=true;return 0;
}
int esp_ota_write(unsigned h,const void* d,size_t n){
 assert(h==88 && started);if(fault=="write")return 1;
 written.insert(written.end(),(uint8_t*)d,(uint8_t*)d+n);return 0;
}
int esp_ota_abort(unsigned){assert(started);aborted=true;started=false;return 0;}
int esp_ota_end(unsigned){assert(started && written==image);started=false;return fault=="end";}
int esp_ota_set_boot_partition(const esp_partition_t* s){
 assert(s==&slot && !started && !aborted && written==image);
 if(fault=="switch")return 1;
 switched=true;return 0;
}
namespace firmware_flash {uint16_t runningPartitionChipId(){return fault=="unknown"?65535:CHIP;}}
namespace freeink {
struct SecureHttpClient{void setCACert(const char*){}void setTimeout(int){}void setUserAgent(const char*){}};
struct FetchSink {function<bool(const uint8_t*,size_t)>write;};
struct Result{bool complete,aborted,stopped;int status;};
Result fetchResumable(string url,int,function<void(SecureHttpClient&,bool)>setup,FetchSink sink,function<bool()>stop){
 string root="https://polka.ikorkod.workers.dev/api/reader-ota/"+string(board_tag::boardName(),board_tag::boardNameLen())+"/";
 bool meta=url==root+"latest";
 if(!meta)assert(url==root+string((char*)manifest.data()+28)+".bin");
 SecureHttpClient http;setup(http,fault!="redirect");if(stop())return {false,true,false,0};
 auto& file=meta?manifest:image;
 for(size_t i=0;i<file.size();){
  size_t len=min(file.size()-i,size_t(i<160?1:2033));
  if(!sink.write(file.data()+i,len))return {false,false,true,200};
  i+=len;
  if(fault=="drop" && i>1000)return {false,false,false,206};
 }
 return {true,false,false,meta?200:206};
}
}
#include <memory>
template<class T> unique_ptr<T> makeUniqueNoThrow(){return make_unique<T>();}
uint32_t millis(){static uint32_t n=0xffffff00u;n+=fault=="timeout"?50000:1;return n;}
