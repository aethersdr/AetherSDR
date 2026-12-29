#define PD_FIRST_REQUEST_LIBRARY 1
#include "pd_first_request.c"
#include "pd_remove.h"
#include <arpa/inet.h>

/* Only a bounded public receipt server is added. Authority and the token hash
 * stay in the signed root worker; this waveform never receives a bearer key. */
static int receipt_listener(void)
{
    int fd=socket(AF_INET6,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0),zero=0;
    struct sockaddr_in6 dual={.sin6_family=AF_INET6,.sin6_port=htons(48996),.sin6_addr=IN6ADDR_ANY_INIT};
    if(fd>=0){
        if(!setsockopt(fd,IPPROTO_IPV6,IPV6_V6ONLY,&zero,sizeof(zero)) &&
           !bind(fd,(struct sockaddr*)&dual,sizeof(dual)) && !listen(fd,4)){return fd;}
        close(fd);
    }
    fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);if(fd<0){return -1;}
    struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(48996),.sin_addr={.s_addr=htonl(INADDR_ANY)}};
    if(bind(fd,(struct sockaddr*)&address,sizeof(address)) || listen(fd,4)){close(fd);return -1;}return fd;
}
static void receipt_reply(int listener,const unsigned char plan[PD_REMOVE_PLAN_SIZE],int finished)
{
    int channel=accept4(listener,NULL,NULL,SOCK_CLOEXEC);if(channel<0){return;}
    struct timeval timeout={1,0};(void)setsockopt(channel,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
    (void)setsockopt(channel,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
    char request[513]={0};ssize_t n=recv(channel,request,sizeof(request)-1,0);char expected[128];const char hex[]="0123456789abcdef";
    memcpy(expected,"GET /v1/removal/",16);for(unsigned i=0;i<32;++i){expected[16+2*i]=hex[plan[212+i]>>4];expected[17+2*i]=hex[plan[212+i]&15];}
    memcpy(expected+80," HTTP/1.",8);int valid=n>=88 && !memcmp(request,expected,88);
    unsigned char receipt[PD_REMOVE_RECEIPT_SIZE],digest[32];struct stat st;
    int fd=valid?open("/var/lib/smartsdr/.aetherpd-removal",O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC):-1;
    int ok=fd>=0 && !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid==0 && st.st_nlink==1 &&
        (st.st_mode&07777)==0644 && st.st_size==sizeof(receipt) && pread(fd,receipt,sizeof(receipt),0)==sizeof(receipt);
    if(fd>=0){close(fd);}crypto_blake2b(digest,32,plan,PD_REMOVE_PLAN_SIZE);
    ok=ok && !memcmp(receipt,"PDRMD001",8) && !crypto_verify32(receipt+8,digest) && !memcmp(receipt+40,plan+148,32) && !memcmp(receipt+72,plan+212,32);
    char header[256];int length=snprintf(header,sizeof(header),"HTTP/1.0 %s\r\nContent-Type: application/octet-stream\r\nCache-Control: no-store\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
        !valid?"404 Not Found":ok?"200 OK":finished?"409 Conflict":"202 Accepted",ok?PD_REMOVE_RECEIPT_SIZE:0);
    if(length>0 && (size_t)length<sizeof(header)){(void)send(channel,header,(size_t)length,MSG_NOSIGNAL);if(ok){(void)send(channel,receipt,sizeof(receipt),MSG_NOSIGNAL);}}
    close(channel);
}
int main(int argc,char** argv)
{
    (void)argv;alarm(400);if(argc!=1 || !ordinary()){return 2;}
    int source=directory(),ram=open("/dev/shm",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(source<0 || ram<0){return 3;}
    int public=snapshot(source,ram,"request",120,120);
    int inputs[3]={snapshot(source,ram,"worker",PD_BOOTSTRAP_PREFIX+1,PD_BOOTSTRAP_PREFIX+PD_BOOTSTRAP_MAX),snapshot(source,ram,"plan",PD_REMOVE_PLAN_SIZE,PD_REMOVE_PLAN_SIZE),snapshot(source,ram,"release",PD_RELEASE_PREFIX,PD_RELEASE_MAX)};
    close(source);unsigned char record[120],plan[PD_REMOVE_PLAN_SIZE],hash[32];struct pd_remove_plan target;
    int ok=public>=0 && inputs[0]>=0 && inputs[1]>=0 && inputs[2]>=0 && pread(public,record,120,0)==120 &&
        !memcmp(record,"PDRPUB01PDDELIV1",16) && !memcmp(record+16,"\0\0\0\100\0\0\0\3",8) &&
        pread(inputs[1],plan,sizeof(plan),0)==sizeof(plan) && pd_remove_parse(plan,sizeof(plan),&target) &&
        !crypto_verify32(target.publisher,pd_release_key) && !memcmp(record+88,target.nonce,32);
    if(public>=0){close(public);}if(ok){crypto_blake2b(hash,32,plan,sizeof(plan));ok=!crypto_verify32(hash,record+56);}
    struct pd_release release;struct pd_bootstrap_artifact worker={0};struct pd_identity identity;
    ok=ok && pd_release_read(inputs[2],pd_release_key,64,1,target.target.firmware,target.target.digest,&release) &&
        pd_bootstrap_artifact_read(inputs[0],pd_release_key,64,3,release.manifest+16,target.target.digest,&worker) &&
        !crypto_verify32(worker.digest,record+24) && pd_identity_probe(&identity) && pd_identity_matches(&identity,1,target.target.firmware,target.target.serial);
    pd_bootstrap_artifact_close(&worker);if(!ok){return 3;}
    int listener=receipt_listener();if(listener<0){return 3;}
    unsigned char configuration[120];memcpy(configuration,"PDXFER01",8);memcpy(configuration+40,record+8,80);
    int random=open("/dev/urandom",O_RDONLY|O_CLOEXEC);if(random<0 || read(random,configuration+8,32)!=32){return 3;}close(random);
    int config=-1,writer=pd_upload_memory_file(ram,&config);close(ram);if(writer<0 || write(writer,configuration,120)!=120){return 3;}close(writer);
    int broker=broker_open(record),root=open("/",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(broker<0 || root<0){return 3;}
    pid_t parent=getpid(),child=fork();if(child<0){return 4;}
    if(!child){close(listener);close(broker);close(config);if(prctl(PR_SET_PDEATHSIG,SIGKILL) || getppid()!=parent){_exit(6);}_exit(sender(root,inputs,configuration+8,record+8));}
    close(root);for(unsigned i=0;i<3;++i){close(inputs[i]);}crypto_wipe(configuration,sizeof(configuration));
    unsigned roles=0,connections=0;int status=0,done=0;
    for(unsigned tick=0;tick<3000;++tick){
        if(!done){pid_t waited=waitpid(child,&status,WNOHANG);if(waited==child){done=1;}else if(waited<0 && errno!=EINTR){break;}}
        struct pollfd ready[2]={{broker,POLLIN,0},{listener,POLLIN,0}};
        if(poll(ready,2,100)<0 && errno!=EINTR){break;}
        if((ready[0].revents&POLLIN) && connections<8){int channel=accept4(broker,NULL,NULL,SOCK_CLOEXEC);if(channel>=0){broker_reply(channel,config,record,&roles);close(channel);++connections;}}
        if(ready[1].revents&POLLIN){receipt_reply(listener,plan,done);}
    }
    if(!done){kill(child,SIGKILL);while(waitpid(child,&status,0)<0 && errno==EINTR){}}
    close(config);close(broker);close(listener);return 0;
}
