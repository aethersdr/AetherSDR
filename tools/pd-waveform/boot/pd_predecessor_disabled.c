/* Independent AetherPD never inspects, stops or replaces a remote-access container. */
#include "pd_predecessor.h"
#include <string.h>
int pd_predecessor_parse(const unsigned char* b,size_t n,struct pd_predecessor* r)
{(void)b;(void)n;memset(r,0,sizeof(*r));return 0;}
int pd_predecessor_probe(struct pd_predecessor* r){memset(r,0,sizeof(*r));return 0;}
int pd_predecessor_absent(void){return 0;}
int pd_predecessor_parse_status(const unsigned char* b,size_t n,struct pd_predecessor* r)
{return pd_predecessor_parse(b,n,r);}
int pd_predecessor_parse_restored(const unsigned char* b,size_t n,const struct pd_recovery* q,struct pd_predecessor* r)
{(void)q;return pd_predecessor_parse(b,n,r);}
int pd_predecessor_restored_status(const struct pd_recovery* q,struct pd_predecessor* r)
{(void)q;memset(r,0,sizeof(*r));return 0;}
int pd_predecessor_format(int restored,char* b,size_t n)
{(void)restored;if(n){b[0]=0;}return 0;}
int pd_predecessor_pin(const struct pd_predecessor* p,int* root,int* state,int* net)
{(void)p;*root=-1;*state=-1;*net=-1;return 0;}
int pd_predecessor_stop(const struct pd_predecessor* p,int root){(void)p;(void)root;return 0;}
int pd_predecessor_stopped(const struct pd_predecessor* p){(void)p;return 0;}
int pd_predecessor_recover(const struct pd_predecessor* p,int root){(void)p;(void)root;return 0;}
int pd_predecessor_recover_fresh(const struct pd_predecessor* p){(void)p;return 0;}
int pd_predecessor_mount_path(const unsigned char* b,size_t n,char layer[65])
{(void)b;(void)n;memset(layer,0,65);return 0;}
int pd_predecessor_image_parse(const unsigned char* b,size_t n,const struct pd_predecessor* p,char layer[65])
{(void)p;return pd_predecessor_mount_path(b,n,layer);}
const char* pd_predecessor_image_format(void){return "";}
int pd_predecessor_image_verify(const struct pd_predecessor* p){(void)p;return 0;}
int pd_predecessor_overlay_verify(const struct pd_predecessor* p){(void)p;return 0;}
int pd_predecessor_retire(int store,const unsigned char* plan){(void)store;(void)plan;return 0;}
int pd_predecessor_restore(int store,const unsigned char* plan){(void)store;(void)plan;return 0;}
