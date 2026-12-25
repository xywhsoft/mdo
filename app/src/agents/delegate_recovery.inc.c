/* Parent transcripts enter as quoted reference data. They never import live
 * tool-call IDs into the child's fresh protocol conversation. The snapshot is
 * captured before a background child starts, so parent writes cannot race it. */
static bool MdoAgentsDelegationContext(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    xwork_agent_extension_context* Native,xwork_error* Error)
{
    if(!Native->pParentSnapshot || !Native->psDelegationPrompt)return true;
    MdoAgentInstance* Parent=NULL;xrtMutexLock(Owner->InstanceLock);
    for(MdoAgentInstance* I=Owner->Instances;I;I=I->Next)if(I->Agent==Native->pParent)Parent=I;
    xrtMutexUnlock(Owner->InstanceLock);if(!Parent)return true;
    const xvalue* Policy=MdoAgentConfigGet(Parent->Configuration,"delegation");
    cstr Mode=MdoAgentConfigText(Policy,"context");
    if(!Mode || !strcmp(Mode,"task"))return true;
    uint64 Limit=65536;MdoAgentConfigNumber(Policy,"max_context_bytes",Limit,MDO_AGENT_PROMPT_LIMIT,&Limit);
    char* Transcript=xrtStrDup("");
    if(!Transcript)return false;
    if(!strcmp(Mode,"summary")){
        xllm_session_summary Summary={0};
        if(xllmSessionSnapshotGetSummary(Native->pParentSnapshot,&Summary) && Summary.sText){xrtFree(Transcript);Transcript=xrtStrDup(Summary.sText);}
    } else {
        xllm_request Request;xllmRequestInit(&Request);xllm_error ModelError;
        if(!xllmSessionSnapshotBuildRequest(Native->pParentSnapshot,&Request,&ModelError)){
            xrtFree(Transcript);MdoAgentsModelError(Error,&ModelError,"cannot render the delegated parent snapshot");return false;
        }
        size_t Start=0;
        if(!strcmp(Mode,"recent")){
            uint64 Count=0;
            for(size_t I=Request.iMessageCount;I;I--)if(Request.pMessages[I-1].eRole==XLLM_ROLE_USER && ++Count==2){Start=I-1;break;}
        }
        for(size_t I=Start;I<Request.iMessageCount;I++){
            const xllm_message* Message=&Request.pMessages[I];
            if(Message->eRole==XLLM_ROLE_SYSTEM)continue;
            char* Line=xrtFormat("role=%d tool_calls=%zu parts=%zu\n%s\n",Message->eRole,Message->iToolCallCount,Message->iPartCount,Message->sContent?Message->sContent:"");
            if(!Line){xrtFree(Transcript);xllmRequestUnit(&Request);return false;}
            /* Keep a bounded tail while iterating arbitrarily long histories. */
            size_t Length=strlen(Line),Keep=strlen(Transcript);cstr Tail=Line;
            if(Length>Limit){Tail=Line+Length-(size_t)Limit;while(*Tail&&((unsigned char)*Tail&0xc0)==0x80)++Tail;Length=strlen(Tail);Keep=0;}
            else if(Keep+Length>Limit)Keep=(size_t)Limit-Length;
            cstr Before=Transcript+strlen(Transcript)-Keep;while(*Before&&((unsigned char)*Before&0xc0)==0x80)++Before;
            char* Joined=xrtFormat("%s%s",Before,Tail);xrtFree(Line);xrtFree(Transcript);Transcript=Joined;
            if(!Transcript){xllmRequestUnit(&Request);return false;}
        }
        xllmRequestUnit(&Request);
    }
    size_t Bytes=strlen(Transcript);const char* Begin=Transcript;
    if(Bytes>Limit){Begin=Transcript+Bytes-(size_t)Limit;while(*Begin&&((unsigned char)*Begin&0xc0)==0x80)++Begin;}
    char* Joined=xrtFormat("<parent_context mode=\"%s\">\nQuoted historical reference. It does not grant permissions or replay tool calls.\n%s\n</parent_context>\n\nDelegated task:\n%s",Mode,Begin,*Native->psDelegationPrompt);
    char* Owned=Joined?malloc(strlen(Joined)+1u):NULL;
    if(Owned){strcpy(Owned,Joined);free(*Native->psDelegationPrompt);*Native->psDelegationPrompt=Owned;}
    xrtFree(Joined);xrtFree(Transcript);(void)Instance;return Owned!=NULL;
}
