/* Static plugin-owned instructions: no filesystem, browser, network or receipt. */
#include "help_documents.inc.h"
static mdo_result BuHelp(void* User,const mdo_sdk_context_v1* C,const xvalue* P,
                         xvalue** Result,mdo_error_v1* E){
    (void)User;const mdo_values_v1* V=C->Api->Values;
    const char* Topic=BuText(C,P,"topic");if(!Topic)Topic="index";
    const BuHelpDocument* Document=NULL;
    for(size_t I=0;I<sizeof(BuHelpDocuments)/sizeof(*BuHelpDocuments);I++)
        if(BuEqual(Topic,BuHelpDocuments[I].Topic))Document=&BuHelpDocuments[I];
    if(!Document)return BuFail(E,"help_topic_invalid","Choose a topic from browser_help()",422);
    xvalue* Value=V->Object(),*Topics=V->Array();
    bool Ok=Value&&Topics&&BuPut(C,Value,"topic",Document->Topic)&&BuPut(C,Value,"title",Document->Title)&&
        BuPut(C,Value,"text",Document->Text)&&BuPut(C,Value,"sha256",Document->Sha256)&&
        BuPut(C,Value,"plugin_version",MDO_PLUGIN_VERSION);
    for(size_t I=0;Ok&&I<sizeof(BuHelpDocuments)/sizeof(*BuHelpDocuments);I++){
        xvalue* Row=V->Object();Ok=Row&&BuPut(C,Row,"topic",BuHelpDocuments[I].Topic)&&
            BuPut(C,Row,"title",BuHelpDocuments[I].Title)&&V->Append(Topics,Row);V->Release(Row);
    }
    Ok=Ok&&V->Set(Value,"topics",Topics);V->Release(Topics);
    if(!Ok){V->Release(Value);return BuFail(E,"allocation_failed","Cannot return bundled help",500);}
    *Result=Value;return MDO_RESULT_OK;
}
