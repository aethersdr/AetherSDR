#define PD_REMOVE_TEST 1
#define main remove_worker_main
#include "pd_remove_worker.c"
#undef main
int main(void)
{
    int release=open("/fixture/release",O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    int plan=open("/fixture/plan",O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    int stage=open("/fixture/stage",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(release<0 || plan<0 || stage<0){return 90;}
    int a=fcntl(release,F_DUPFD_CLOEXEC,32),b=fcntl(plan,F_DUPFD_CLOEXEC,32),c=fcntl(stage,F_DUPFD_CLOEXEC,32);
    if(a<0 || b<0 || c<0 || dup2(a,0)<0 || dup2(b,4)<0 || dup2(c,7)<0){return 90;}
    close(a);close(b);close(c);char* args[]={"pd-remove-worker","--delivered",NULL};return remove_worker_main(2,args);
}
