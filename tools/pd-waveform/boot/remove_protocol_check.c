#include "pd_remove.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int main(int argc,char** argv)
{
    if(argc<3){return 2;}unsigned char bytes[4096],plan[PD_REMOVE_PLAN_SIZE];
    int fd=open(argv[2],O_RDONLY);if(fd<0){return 2;}ssize_t n=read(fd,bytes,sizeof(bytes));close(fd);
    struct pd_remove_plan parsed;
    if(!strcmp(argv[1],"plan")){return n>=0 && pd_remove_parse(bytes,(size_t)n,&parsed)?0:1;}
    if(argc!=4){return 2;}fd=open(argv[3],O_RDONLY);if(fd<0){return 2;}ssize_t size=read(fd,plan,sizeof(plan));close(fd);
    unsigned char key[32],receipt[PD_REMOVE_RECEIPT_SIZE];
    if(size!=sizeof(plan) || !pd_remove_parse(plan,sizeof(plan),&parsed) || n<0 || !pd_remove_control(bytes,(size_t)n,parsed.installation,key)){return 1;}
    if(!strcmp(argv[1],"control")){return 0;}if(strcmp(argv[1],"receipt")){return 2;}
    pd_remove_receipt(plan,key,receipt);return fwrite(receipt,1,sizeof(receipt),stdout)==sizeof(receipt)?0:2;
}
