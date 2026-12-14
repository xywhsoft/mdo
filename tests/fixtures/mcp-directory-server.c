#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif
/* Small real stdio MCP peer. No network, keys, or test logging. */
static int field(const char* json,const char* key,char* out,size_t limit,int raw)
{
    char pattern[80];snprintf(pattern,sizeof(pattern),"\"%s\"",key);const char* p=strstr(json,pattern);if(!p)return 0;
    p=strchr(p+strlen(pattern),':');if(!p)return 0;p++;while(isspace((unsigned char)*p))p++;
    const char* begin=p;size_t n=0;
    if(*p=='"'){p++;while(*p&&*p!='"')p++;if(!*p)return 0;p++;if(!raw){begin++;n=(size_t)(p-begin-1);}else n=(size_t)(p-begin);}
    else {while(*p&&*p!=','&&*p!='}'&&!isspace((unsigned char)*p))p++;n=(size_t)(p-begin);}
    if(!n||n>=limit)return 0;memcpy(out,begin,n);out[n]=0;return 1;
}
int main(int argc,char** argv)
{
#if !defined(QA_STANDALONE)
    const char* token=getenv("QA_PRIVATE_TOKEN"),*root=getenv("MDO_EXTENSION_ROOT"),*digest=getenv("MDO_EXTENSION_DIGEST");
#endif
    char path[4096];
#if defined(QA_STANDALONE)
    if(argc==7 && strstr(argv[1],"npx-cli.js")){
        if(strcmp(argv[2],"--include")||strcmp(argv[3],"word with spaces")||
           strcmp(argv[4],"--include")||strcmp(argv[5],"")||strcmp(argv[6],"a&b"))return 4;
    }else if(argc!=2||strcmp(argv[1],"word with spaces"))return 4;
#else
    if(!root||snprintf(path,sizeof(path),"%s/support/banner.txt",root)>=(int)sizeof(path))return 4;
    int require_token=argc==3&&!strcmp(argv[2],"require-token");
    FILE* support=fopen(path,"rb");if((argc!=2&&!require_token)||!digest||!support)return 4;
#ifndef QA_AUTO
    if(!token||!*token)return 4;
#else
    if(require_token&&(!token||!*token))return 4;
#endif
    fclose(support);
#endif
    char line[65536],method[256],id[256];int initialized=0;
    while(fgets(line,sizeof(line),stdin)){
        if(!field(line,"method",method,sizeof(method),0))continue;
        if(!strcmp(method,"notifications/initialized")){initialized=1;continue;}
        if(!field(line,"id",id,sizeof(id),1))continue;
        if(!strcmp(method,"initialize"))printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{\"tools\":{},\"resources\":{}},\"serverInfo\":{\"name\":\"directory-fixture\",\"version\":\"1\"}}}\n",id);
        else if(initialized&&!strcmp(method,"tools/list"))printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"tools\":[{\"name\":\"echo\",\"description\":\"Directory fixture\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}},\"annotations\":{\"readOnlyHint\":true}},{\"name\":\"bad\",\"inputSchema\":false},{\"name\":\"echo\",\"inputSchema\":{\"type\":\"object\"}},{\"name\":\"badroot\",\"inputSchema\":{\"type\":\"array\"}}]}}\n",id);
        else if(initialized&&!strcmp(method,"resources/read")){
            if(strstr(line,"fixture://slow")){
                const char* data=getenv("MDO_EXTENSION_DATA");
                if(!data||snprintf(path,sizeof(path),"%s/busy",data)>=(int)sizeof(path))return 5;
                FILE* marker=fopen(path,"wb");if(!marker)return 5;fputs("busy",marker);fclose(marker);
#if defined(_WIN32)
                Sleep(500);
#else
                usleep(500000);
#endif
            }
            printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"contents\":[{\"uri\":\"fixture://marker\",\"mimeType\":\"text/plain\",\"text\":\"%s\"}]}}\n",id,argv[1]);
        }
        else printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{}}\n",id);
        fflush(stdout);
    }return 0;
}
