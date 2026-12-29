#include "pd_remove.h"
#include "monocypher.h"
#include <string.h>
static int nonzero(const unsigned char* p,size_t n){unsigned v=0;for(size_t i=0;i<n;++i){v|=p[i];}return v!=0;}
int pd_remove_parse(const unsigned char* bytes,size_t size,struct pd_remove_plan* plan)
{
    memset(plan,0,sizeof(*plan));
    if(size!=PD_REMOVE_PLAN_SIZE || memcmp(bytes,"PDRMV001",8) ||
       !pd_approval_parse(bytes+8,PD_APPROVAL_SIZE,&plan->target) || !nonzero(bytes+148,32) ||
       !nonzero(bytes+180,32) || !nonzero(bytes+212,32) || !nonzero(bytes+244,32) || !nonzero(bytes+276,32)){return 0;}
    memcpy(plan->installation,bytes+148,32);memcpy(plan->publisher,bytes+180,32);memcpy(plan->nonce,bytes+212,32);memcpy(plan->owner_commitment,bytes+244,32);return 1;
}
int pd_remove_authorized(const unsigned char plan[PD_REMOVE_PLAN_SIZE],const unsigned char key[32])
{
    unsigned char commitment[32],proof[32];crypto_blake2b(commitment,32,key,32);
    crypto_blake2b_keyed(proof,32,key,32,plan,276);
    return !crypto_verify32(commitment,plan+244) && !crypto_verify32(proof,plan+276);
}
void pd_remove_receipt(const unsigned char plan[PD_REMOVE_PLAN_SIZE],const unsigned char key[32],unsigned char receipt[PD_REMOVE_RECEIPT_SIZE])
{
    memset(receipt,0,PD_REMOVE_RECEIPT_SIZE);memcpy(receipt,"PDRMD001",8);
    crypto_blake2b(receipt+8,32,plan,PD_REMOVE_PLAN_SIZE);memcpy(receipt+40,plan+148,32);memcpy(receipt+72,plan+212,32);
    crypto_blake2b_keyed(receipt+112,32,key,32,receipt,112);
}
struct json_cursor { const unsigned char* p;const unsigned char* end;unsigned tokens; };
static void json_space(struct json_cursor* c)
{
    while(c->p<c->end && (*c->p==' ' || *c->p=='\t' || *c->p=='\r' || *c->p=='\n')){++c->p;}
}
static int json_take(struct json_cursor* c,unsigned char value)
{
    json_space(c);if(c->p==c->end || *c->p!=value){return 0;}++c->p;return 1;
}
static int json_hex(unsigned char c)
{
    return (c>='0' && c<='9') || (c>='a' && c<='f') || (c>='A' && c<='F');
}
static int json_string(struct json_cursor* c,char* output,size_t capacity)
{
    if(!json_take(c,'"')){return 0;}size_t used=0;
    while(c->p<c->end){
        unsigned char value=*c->p++;
        if(value=='"'){if(output){output[used]=0;}return 1;}
        if(value<32){return 0;}
        if(value=='\\'){
            /* Known identity/key fields have an ASCII wire representation.
             * Unknown extension values may use JSON escapes. */
            if(output || c->p==c->end){return 0;}value=*c->p++;
            if(value=='u'){
                if((size_t)(c->end-c->p)<4){return 0;}
                for(unsigned i=0;i<4;++i){if(!json_hex(*c->p++)){return 0;}}
            }else if(!value || !strchr("\"\\/bfnrt",value)){return 0;}
        }else if(output){
            if(value>126 || used+1>=capacity){return 0;}output[used++]=(char)value;
        }
    }
    return 0;
}
static int json_literal(struct json_cursor* c,const char* value)
{
    json_space(c);size_t size=strlen(value);
    if((size_t)(c->end-c->p)<size || memcmp(c->p,value,size)){return 0;}c->p+=size;return 1;
}
static int json_skip(struct json_cursor* c,unsigned depth)
{
    json_space(c);if(depth>16 || ++c->tokens>8192 || c->p==c->end){return 0;}
    unsigned char first=*c->p;
    if(first=='"'){return json_string(c,NULL,0);}
    if(first=='{' || first=='['){
        ++c->p;unsigned char end=first=='{'?'}':']';if(json_take(c,end)){return 1;}
        do{
            if(first=='{' && (!json_string(c,NULL,0) || !json_take(c,':'))){return 0;}
            if(!json_skip(c,depth+1)){return 0;}
            if(json_take(c,end)){return 1;}
        }while(json_take(c,','));return 0;
    }
    if(first=='t'){return json_literal(c,"true");}if(first=='f'){return json_literal(c,"false");}
    if(first=='n'){return json_literal(c,"null");}
    if(*c->p=='-'){++c->p;}if(c->p==c->end){return 0;}
    if(*c->p=='0'){++c->p;}
    else{
        if(*c->p<'1' || *c->p>'9'){return 0;}
        do{++c->p;}while(c->p<c->end && *c->p>='0' && *c->p<='9');
    }
    if(c->p<c->end && *c->p=='.'){
        ++c->p;const unsigned char* begin=c->p;
        while(c->p<c->end && *c->p>='0' && *c->p<='9'){++c->p;}if(c->p==begin){return 0;}
    }
    if(c->p<c->end && (*c->p=='e' || *c->p=='E')){
        ++c->p;if(c->p<c->end && (*c->p=='+' || *c->p=='-')){++c->p;}
        const unsigned char* begin=c->p;
        while(c->p<c->end && *c->p>='0' && *c->p<='9'){++c->p;}if(c->p==begin){return 0;}
    }
    return 1;
}

static int control_hex(const char* text,unsigned char output[32])
{
    if(strlen(text)!=64){return 0;}
    for(unsigned i=0;i<32;++i){unsigned v=0;for(unsigned j=0;j<2;++j){unsigned char c=(unsigned char)text[2*i+j];
        if(c>='0' && c<='9'){v=v*16+c-'0';}else if(c>='a' && c<='f'){v=v*16+c-'a'+10;}else{return 0;}}
        output[i]=(unsigned char)v;}return nonzero(output,32);
}
int pd_remove_control(const unsigned char* bytes,size_t size,const unsigned char installation[32],unsigned char key[32])
{
    memset(key,0,32);if(!size || size>2048){return 0;}struct json_cursor c={bytes,bytes+size,0};
    unsigned seen=0;char token[65]={0},id[65]={0};unsigned char decoded[32];
    if(!json_take(&c,'{')){return 0;}
    do{
        char name[32];if(!json_string(&c,name,sizeof(name)) || !json_take(&c,':')){return 0;}
        unsigned bit=0;int ok=0;
        if(!strcmp(name,"service")){char value[16];bit=1;ok=json_string(&c,value,sizeof(value)) && !strcmp(value,"aetherpd");}
        else if(!strcmp(name,"schema")){bit=2;ok=json_literal(&c,"1");}
        else if(!strcmp(name,"name")){char value[64];bit=4;ok=json_string(&c,value,sizeof(value)) && value[0];}
        else if(!strcmp(name,"token_sha256")){bit=8;ok=json_string(&c,token,sizeof(token));}
        else if(!strcmp(name,"installation_id")){bit=16;ok=json_string(&c,id,sizeof(id));}
        else{ok=json_skip(&c,0);}
        if(!ok || (seen&bit)){return 0;}seen|=bit;
        if(json_take(&c,'}')){
            json_space(&c);return c.p==c.end && seen==31 && control_hex(id,decoded) && !crypto_verify32(decoded,installation) && control_hex(token,key);
        }
    }while(json_take(&c,','));return 0;
}
