#ifndef AETHER_PD_REMOVE_H
#define AETHER_PD_REMOVE_H
#include "pd_approval.h"
enum { PD_REMOVE_PLAN_SIZE=308,PD_REMOVE_RECEIPT_SIZE=144 };
struct pd_remove_plan {
    struct pd_approval target;
    unsigned char installation[32],publisher[32],nonce[32],owner_commitment[32];
};
int pd_remove_parse(const unsigned char* bytes,size_t size,struct pd_remove_plan* plan);
int pd_remove_authorized(const unsigned char plan[PD_REMOVE_PLAN_SIZE],const unsigned char key[32]);
/* The key is the private control.json token_sha256, never a bearer on the wire. */
void pd_remove_receipt(const unsigned char plan[PD_REMOVE_PLAN_SIZE],const unsigned char key[32],
                       unsigned char receipt[PD_REMOVE_RECEIPT_SIZE]);
int pd_remove_control(const unsigned char* bytes,size_t size,const unsigned char installation[32],unsigned char key[32]);
#endif
