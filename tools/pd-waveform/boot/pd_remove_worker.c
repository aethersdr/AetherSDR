#define _GNU_SOURCE
#include "pd_remove.h"
#include "pd_release.h"
#include "pd_release_key.h"
#include "pd_identity.h"
#include "pd_installation.h"
#include "pd_bundle.h"
#include "pd_store.h"
#include "pd_generation.h"
#include "pd_pair.h"
#include "pd_service.h"
#include "pd_delivery_lease.h"
#include "monocypher.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

enum { kNodes=512,kJournal=428,kDepth=12 };
static const char* const kUnits[]={"aetherpd-boot.service","aetherpd-start.socket","aetherpd-start@.service","aetherpd-shim.service"};
static const char kMarker[]=".aetherpd-removal";
struct node {int parent,fd;char name[128];struct stat identity;};
struct tree {struct node nodes[kNodes];unsigned used;dev_t device;unsigned long long bytes;};
static uid_t control_owner(void)
{
#ifdef PD_REMOVE_TEST
    return getuid();
#else
    return 78666;
#endif
}
static void checkpoint(const char* point)
{
#ifdef PD_REMOVE_TEST
    char value[64]={0};int fd=open("/fixture/fault",O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd>=0){ssize_t n=read(fd,value,sizeof(value)-1);close(fd);if(n>0 && !strcmp(value,point)){raise(SIGKILL);}}
#else
    (void)point;
#endif
}
static int same(const struct stat* a,const struct stat* b){return a->st_dev==b->st_dev && a->st_ino==b->st_ino;}
static int root_directory(int fd)
{struct stat st;return fd>=0 && !fstat(fd,&st) && S_ISDIR(st.st_mode) && st.st_uid==0 && !(st.st_mode&0022);}
static int read_all(int fd,void* data,size_t size)
{unsigned char* p=data;size_t at=0;while(at<size){ssize_t n=pread(fd,p+at,size-at,(off_t)at);if(n<0 && errno==EINTR){continue;}if(n<=0){return 0;}at+=(size_t)n;}return 1;}
static int write_all(int fd,const void* data,size_t size)
{const unsigned char* p=data;while(size){ssize_t n=write(fd,p,size);if(n<0 && errno==EINTR){continue;}if(n<=0){return 0;}p+=n;size-=(size_t)n;}return 1;}
static int file(int parent,const char* name,mode_t mode,size_t minimum,size_t maximum)
{
    int fd=openat(parent,name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);struct stat st;
    if(fd<0){return -1;}
    if(fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_nlink!=1 || (st.st_mode&07777)!=mode ||
       st.st_size<(off_t)minimum || st.st_size>(off_t)maximum){close(fd);return -1;}return fd;
}
static int path(int root,const char* const* parts,unsigned count)
{
    int parent=fcntl(root,F_DUPFD_CLOEXEC,16);
    for(unsigned i=0;parent>=0 && i<count;++i){int next=openat(parent,parts[i],O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);close(parent);parent=next;if(!root_directory(parent)){if(parent>=0){close(parent);}return -1;}}
    return parent;
}
static int valid_name(const char* name)
{
    size_t n=strlen(name);if(!n || n>=128 || !strcmp(name,".") || !strcmp(name,"..")){return 0;}
    for(size_t i=0;i<n;++i){unsigned char c=(unsigned char)name[i];if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||strchr(".-_@",c))){return 0;}}return 1;
}
static void close_tree(struct tree* tree)
{for(unsigned i=0;i<tree->used;++i){if(tree->nodes[i].fd>=0){close(tree->nodes[i].fd);tree->nodes[i].fd=-1;}}}
static int scan(struct tree* tree,int parent,const char* name,unsigned depth)
{
    if(depth>kDepth || tree->used>=kNodes || !valid_name(name)){return 0;}
    struct node* node=&tree->nodes[tree->used++];node->fd=-1;node->parent=parent;memcpy(node->name,name,strlen(name)+1);
    if(fstatat(parent,name,&node->identity,AT_SYMLINK_NOFOLLOW)){return 0;}
    const struct stat* st=&node->identity;
    if(st->st_dev!=tree->device || (st->st_uid!=0 && st->st_uid!=control_owner()) || (st->st_mode&07022)){return 0;}
    int directory=S_ISDIR(st->st_mode);
    if(!directory && !S_ISREG(st->st_mode) && !(S_ISSOCK(st->st_mode) && st->st_uid==0 && !strcmp(name,"start.sock"))){return 0;}
    if(!directory && st->st_nlink!=1){return 0;}
    if(S_ISSOCK(st->st_mode)){return 1;}
    node->fd=openat(parent,name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|(directory?O_DIRECTORY:0));struct stat pinned;
    if(node->fd<0 || fstat(node->fd,&pinned) || !same(st,&pinned)){return 0;}
    if(!directory){tree->bytes+=(unsigned long long)st->st_size;return st->st_size>=0 && tree->bytes<=96ULL*1024*1024;}
    int listing=openat(node->fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);DIR* entries=listing>=0?fdopendir(listing):NULL;
    if(!entries){if(listing>=0){close(listing);}return 0;}int ok=1;struct dirent* entry;
    errno=0;while(ok && (entry=readdir(entries))){
        if(!strcmp(entry->d_name,".") || !strcmp(entry->d_name,"..")){continue;}
        if(!strcmp(entry->d_name,"tsnet") || !strcmp(entry->d_name,"provision.json")){ok=0;break;}
        ok=scan(tree,node->fd,entry->d_name,depth+1);errno=0;
    }
    if(errno){ok=0;}closedir(entries);return ok;
}
static int erase(struct tree* tree)
{
    for(unsigned i=tree->used;i>0;--i){struct node* node=&tree->nodes[i-1];struct stat st;
        if(fstatat(node->parent,node->name,&st,AT_SYMLINK_NOFOLLOW) || !same(&st,&node->identity) ||
           unlinkat(node->parent,node->name,S_ISDIR(st.st_mode)?AT_REMOVEDIR:0) || fsync(node->parent)){return 0;}}
    return 1;
}
static int publish(int parent,const unsigned char* bytes,size_t size,mode_t mode)
{
    const char* partial=".aetherpd-removal.new";struct stat st;
    if(fstatat(parent,partial,&st,AT_SYMLINK_NOFOLLOW)==0){
        unsigned char prefix[kJournal];int old=openat(parent,partial,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
        int owned=old>=0 && !fstat(old,&st) && S_ISREG(st.st_mode) && st.st_uid==0 && st.st_nlink==1 &&
            ((st.st_mode&07777)==0600 || (st.st_mode&07777)==mode) && st.st_size>=0 && st.st_size<=(off_t)size &&
            read_all(old,prefix,(size_t)st.st_size) && !memcmp(prefix,bytes,(size_t)st.st_size);
        if(old>=0){close(old);}if(!owned || unlinkat(parent,partial,0) || fsync(parent)){return 0;}
    }else if(errno!=ENOENT){return 0;}
    int fd=openat(parent,partial,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    int ok=fd>=0 && write_all(fd,bytes,size) && !fchmod(fd,mode) && !fsync(fd);
    if(fd>=0){close(fd);}return ok && !renameat(parent,partial,parent,kMarker) && !fsync(parent);
}
static int journal(int parent,const unsigned char plan[PD_REMOVE_PLAN_SIZE],unsigned char key[32],int* complete,unsigned char intent[kJournal])
{
    *complete=0;int fd=file(parent,kMarker,0600,kJournal,kJournal);unsigned char bytes[kJournal],hash[32];
    if(fd>=0){struct stat st;int ok=!fstat(fd,&st) && st.st_uid==0 && read_all(fd,bytes,sizeof(bytes));close(fd);
        crypto_blake2b(hash,32,bytes,kJournal-32);
        if(!ok || memcmp(bytes,"PDRMJ002",8) || memcmp(bytes+8,plan,PD_REMOVE_PLAN_SIZE) || crypto_verify32(hash,bytes+kJournal-32)){return -1;}
        memcpy(key,bytes+8+PD_REMOVE_PLAN_SIZE,32);crypto_blake2b(hash,32,key,32);
        if(crypto_verify32(hash,plan+244) || !pd_remove_authorized(plan,key)){return -1;}memcpy(intent,bytes,sizeof(bytes));return 2;}
    fd=file(parent,kMarker,0644,PD_REMOVE_RECEIPT_SIZE,PD_REMOVE_RECEIPT_SIZE);
    if(fd>=0){struct stat st;unsigned char receipt[PD_REMOVE_RECEIPT_SIZE];int ok=!fstat(fd,&st) && st.st_uid==0 && read_all(fd,receipt,sizeof(receipt));close(fd);
        crypto_blake2b(hash,32,plan,PD_REMOVE_PLAN_SIZE);
        if(ok && !memcmp(receipt,"PDRMD001",8) && !crypto_verify32(receipt+8,hash) && !memcmp(receipt+40,plan+148,32) && !memcmp(receipt+72,plan+212,32)){*complete=1;return 1;}return 0;}
    struct stat st;return fstatat(parent,kMarker,&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT?0:-1;
}
static int arp_retired(int run,int remove)
{
    const char* name=".aetherpd-fixed-arp.8600";struct stat st;
    int fd=file(run,name,0600,0,0);
    if(fd<0){return fstatat(run,name,&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT;}
    int ok=!fstat(fd,&st) && st.st_uid==0;close(fd);
    return ok && (!remove || (!unlinkat(run,name,0) && !fsync(run)));
}
static int receive_idle(void)
{
#ifdef PD_REMOVE_TEST
    return access("/fixture/transmitting",F_OK)!=0;
#else
    int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);if(fd<0){return 0;}
    struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(4992),.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
    int ok=!connect(fd,(struct sockaddr*)&address,sizeof(address)) || errno==EINPROGRESS;
    struct pollfd wait={fd,POLLOUT,0};int error=0;socklen_t length=sizeof(error);
    ok=ok && poll(&wait,1,2000)>0 && !getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&length) && !error;
    const char command[]="C970203|sub interlock all\n";ok=ok && send(fd,command,sizeof(command)-1,MSG_NOSIGNAL)==(ssize_t)sizeof(command)-1;
    char bytes[8192];size_t used=0;int idle=0;
    for(unsigned tick=0;ok && !idle && tick<40;++tick){wait.events=POLLIN;if(poll(&wait,1,100)<=0){continue;}
        ssize_t n=read(fd,bytes+used,sizeof(bytes)-used-1);if(n<=0){ok=0;break;}used+=(size_t)n;bytes[used]=0;
        char* line=bytes;char* end=NULL;
        while((end=strchr(line,'\n'))){*end=0;if(strstr(line,"|interlock ")){
            if(strstr(line," state=RECEIVE") && (!strstr(line," state=RECEIVE")[14] || strchr(" \r",strstr(line," state=RECEIVE")[14]))){idle=1;}
            else if(strstr(line," state=")){ok=0;}}
            line=end+1;}
        size_t rest=used-(size_t)(line-bytes);memmove(bytes,line,rest);used=rest;if(used==sizeof(bytes)-1){ok=0;}
    }
    close(fd);return ok && idle;
#endif
}
static int control(int store,const struct pd_remove_plan* plan,unsigned char key[32])
{
    int state=openat(store,"state",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat st;unsigned char bytes[2048],commitment[32];
    int ok=state>=0 && !fstat(state,&st) && st.st_uid==control_owner() && (st.st_mode&07777)==0700;
    int cfg=ok?file(state,"control.json",0600,1,sizeof(bytes)):-1;
    ok=cfg>=0 && !fstat(cfg,&st) && st.st_uid==control_owner() && read_all(cfg,bytes,(size_t)st.st_size) && pd_remove_control(bytes,(size_t)st.st_size,plan->installation,key);
    if(cfg>=0){close(cfg);}if(state>=0){close(state);}crypto_wipe(bytes,sizeof(bytes));
    if(ok){crypto_blake2b(commitment,32,key,32);ok=!crypto_verify32(commitment,plan->owner_commitment);}return ok;
}
static int units_match(int units,const struct pd_release* release,int missing)
{
    for(unsigned i=0;i<4;++i){const char* expected=pd_release_unit_text(release,i);if(!expected){return 0;}
        size_t size=strlen(expected);int fd=file(units,kUnits[i],0644,size,size);struct stat st;unsigned char bytes[16384];
        if(fd<0 && missing && fstatat(units,kUnits[i],&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT){continue;}
        int ok=fd>=0 && size<=sizeof(bytes) && !fstat(fd,&st) && st.st_uid==0 && read_all(fd,bytes,size) && !memcmp(bytes,expected,size);
        if(fd>=0){close(fd);}if(!ok){return 0;}}
    return 1;
}
static int target(int store,int runtime,const struct pd_remove_plan* plan,const struct pd_release* release)
{
#ifdef PD_REMOVE_TEST
    (void)store;(void)runtime;(void)plan;(void)release;return 1;
#else
    struct pd_identity identity;if(!pd_identity_probe(&identity) || !pd_identity_matches(&identity,plan->target.profile,plan->target.firmware,plan->target.serial) || !pd_installation_publish(store,runtime)){return 0;}
    unsigned char view[PD_INSTALLATION_SIZE];int fd=file(runtime,"installation",0444,sizeof(view),sizeof(view));struct stat st;
    int ok=fd>=0 && !fstat(fd,&st) && st.st_uid==0 && read_all(fd,view,sizeof(view)) &&
        !crypto_verify32(view+48,plan->target.digest) && !crypto_verify32(view+80,plan->publisher);
    if(fd>=0){close(fd);}if(!ok){return 0;}
    struct pd_generation generation={.directory=-1,.stage=-1,.control=-1};int selected=pd_generation_active(store,&generation),payload=-1;
    struct pd_pair pair={.lease=-1,.boot=-1,.payload=-1};
    if(selected==1){ok=pd_pair_acquire(generation.control,generation.stage,plan->publisher,release->arch,&identity,&pair);if(ok){payload=pair.payload;}}
    else if(selected==0){struct pd_selection selection;int slots=openat(store,"slots",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        ok=slots>=0 && pd_selection_read(store,&selection)==1;if(ok){payload=pd_store_slot(slots,selection.current);}if(slots>=0){close(slots);}}
    else{ok=0;}
    unsigned char digest[32];struct pd_bundle bundle;
    ok=ok && payload>=0 && pd_bundle_hash(payload,digest) && !crypto_verify32(digest,release->manifest+84+2*36) &&
        pd_bundle_read(payload,plan->publisher,release->arch,&bundle) && pd_bundle_validate(payload,&bundle);
    if(selected==0 && payload>=0){close(payload);}pd_pair_close(&pair);pd_generation_close(&generation);return ok;
#endif
}
static void encode64(unsigned char* out,unsigned long long value)
{for(unsigned i=0;i<8;++i){out[7-i]=(unsigned char)value;value>>=8;}}
static unsigned long long decode64(const unsigned char* in)
{unsigned long long value=0;for(unsigned i=0;i<8;++i){value=value*256+in[i];}return value;}
static int old_store(int store,const unsigned char intent[kJournal])
{
    struct stat st;if(fstat(store,&st) || (unsigned long long)st.st_dev!=decode64(intent+348) || (unsigned long long)st.st_ino!=decode64(intent+356)){return 0;}
    int fd=file(store,"intent",0600,32,32);unsigned char hash[32];
    if(fd<0){return errno==ENOENT;}int ok=read_all(fd,hash,sizeof(hash)) && !crypto_verify32(hash,intent+364);close(fd);return ok;
}
int main(int argc,char** argv)
{
    if(argc!=2 || strcmp(argv[1],"--delivered") || getuid()!=0 || geteuid()!=0 || !pd_delivery_lease_adopt()){return 2;}
    unsigned char bytes[PD_REMOVE_PLAN_SIZE],key[32]={0};struct pd_remove_plan plan;struct pd_release release;
    if(!read_all(4,bytes,sizeof(bytes)) || !pd_remove_parse(bytes,sizeof(bytes),&plan) || crypto_verify32(plan.publisher,pd_release_key) ||
       !pd_release_read(0,pd_release_key,64,plan.target.profile,plan.target.firmware,plan.target.digest,&release)){return 3;}
    int root=open("/",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);const char* const persistent_parts[]={"var","lib","smartsdr"};const char* const system[]={"etc","systemd","system"};
    int parent=path(root,persistent_parts,3),units=path(root,system,3),run=openat(root,"run",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(root>=0){close(root);}
    if(parent<0 || units<0 || !root_directory(run)){return 3;}
    int lock=openat(parent,".aetherpd-removal.lock",O_CREAT|O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC,0600);struct stat st;
    if(lock<0 || fstat(lock,&st) || !S_ISREG(st.st_mode) || st.st_uid!=0 || st.st_nlink!=1 || (st.st_mode&07777)!=0600 || flock(lock,LOCK_EX|LOCK_NB)){return 3;}
    unsigned char intent[kJournal]={0};
    int store=openat(parent,"aetherpd",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC),store_error=errno,complete=0,previous=journal(parent,bytes,key,&complete,intent);
    if(previous<0){return 3;}
    if(store<0){if(store_error!=ENOENT || previous<1){return 3;}if(complete){return unlinkat(parent,".aetherpd-removal.lock",0) || fsync(parent)?4:0;}if(previous!=2){return 3;}}
    if(store>=0 && !root_directory(store)){return 3;}
    if(complete && store>=0){return 3;}
    if(store>=0 && previous>0 && !old_store(store,intent)){return 3;}
    if(store>=0 && previous==0){
        if(!control(store,&plan,key) || !pd_remove_authorized(bytes,key) || !units_match(units,&release,0) || !receive_idle()){return 3;}
        int runtime=openat(run,"aetherpd",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(runtime<0 || !target(store,runtime,&plan,&release)){return 3;}close(runtime);
        for(const char* const* p=(const char* const[]){"aetherpd-installation","aetherpd-upgrade",NULL};*p;++p){if(!fstatat(parent,*p,&st,AT_SYMLINK_NOFOLLOW) || errno!=ENOENT){return 3;}}
        struct tree* check=calloc(1,sizeof(*check));
        if(!check || fstat(parent,&st)){free(check);return 3;}check->device=st.st_dev;
        int safe=scan(check,parent,"aetherpd",0);close_tree(check);free(check);if(!safe){return 3;}
        memcpy(intent,"PDRMJ002",8);memcpy(intent+8,bytes,sizeof(bytes));memcpy(intent+8+sizeof(bytes),key,32);
        if(fstat(store,&st)){return 3;}encode64(intent+348,(unsigned long long)st.st_dev);encode64(intent+356,(unsigned long long)st.st_ino);
        int original=file(store,"intent",0600,32,32);if(original<0 || !read_all(original,intent+364,32)){return 3;}close(original);
        crypto_blake2b(intent+kJournal-32,32,intent,kJournal-32);
    }
    if(!receive_idle()){return 4;}
    int full_units=units_match(units,&release,0);
#ifdef PD_REMOVE_TEST
    int quiet=access("/fixture/stop-failed",F_OK)!=0;
#else
    int quiet=full_units?pd_service_quiesce():
        (previous==2 && store<0 && fstatat(run,"aetherpd",&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT && pd_service_runtime_quiet());
#endif
    if(!quiet || !arp_retired(run,0)){return 4;}
    if(previous!=2){
        unsigned char current_key[32];
        if(!control(store,&plan,current_key) || crypto_verify32(current_key,key)){return 4;}
        if(!publish(parent,intent,sizeof(intent),0600)){return 4;}
    }
    checkpoint("journal");
    if(full_units && !pd_service_primary_autostart(units,0)){return 4;}
    struct tree* persistent=calloc(1,sizeof(*persistent));struct tree* runtime=calloc(1,sizeof(*runtime));
    if(!persistent || !runtime){return 4;}
    if(fstat(parent,&st)){return 4;}persistent->device=st.st_dev;
    if(fstat(run,&st)){return 4;}runtime->device=st.st_dev;
    int have_runtime=!fstatat(run,"aetherpd",&st,AT_SYMLINK_NOFOLLOW);
    int ok=(!have_runtime && errno==ENOENT) || (have_runtime && scan(runtime,run,"aetherpd",0));
    if(store>=0){ok=ok && scan(persistent,parent,"aetherpd",0);}
    ok=ok && units_match(units,&release,1);
    if(ok){ok=erase(runtime);}
    if(ok){checkpoint("runtime");ok=erase(persistent);}
    if(ok){checkpoint("store");}
    for(unsigned i=0;ok && i<4;++i){ok=(!unlinkat(units,kUnits[i],0) || errno==ENOENT) && !fsync(units);}
    if(ok){checkpoint("units");}
    close_tree(runtime);close_tree(persistent);free(runtime);free(persistent);
#ifndef PD_REMOVE_TEST
    ok=ok && pd_service_reload();
#endif
    if(!ok || !arp_retired(run,1)){crypto_wipe(key,sizeof(key));return 4;}
    unsigned char receipt[PD_REMOVE_RECEIPT_SIZE];pd_remove_receipt(bytes,key,receipt);crypto_wipe(key,sizeof(key));
    if(!publish(parent,receipt,sizeof(receipt),0644)){return 4;}
    checkpoint("receipt");
    if(unlinkat(parent,".aetherpd-removal.lock",0) || fsync(parent)){return 4;}
    if(store>=0){close(store);}close(units);close(run);close(parent);close(lock);return 0;
}
