/* A suite coordinates ordinary directory packages. Only the manager may
 * produce local archive paths. Never forward client-supplied package rows. */
static const xvalue* MdoSuiteOwners(const xvalue* Record){
    return xrtValueObjectGet(Record,XRT_STR_LITERAL("suite_owners"));
}
static bool MdoSuiteMember(const xvalue* State,const xvalue* Row,cstr Suite,bool* Exclusive){
    char* Key=MdoExtKey(MdoExtensionText(Row,"kind",32),MdoExtensionText(Row,"directory_id",96));
    const xvalue* R=Key?xrtValueObjectGet(State,xrtStrView(Key)):NULL,*Owners=MdoSuiteOwners(R);xrtFree(Key);
    bool Own=Owners&&xrtValueObjectHas(Owners,xrtStrView(Suite));
    *Exclusive=Own&&xrtValueCount(Owners)==1&&MdoGraphBool(R,"suite_managed",false);
    return Own;
}
static bool MdoSuiteDetach(MdoExtensionGraph* G,const xvalue* State,cstr Suite,bool* Selected,xvalue* Items,char Error[512]){
    bool* Drop=xrtCalloc(G->Count?G->Count:1,sizeof(bool));if(!Drop)return false;
    for(size_t I=0;I<G->Count;I++)Selected[I]=MdoSuiteMember(State,G->Nodes[I].Row,Suite,&Drop[I]);
    /* Protect transitive providers of other installations, even disabled ones. */
    for(size_t P=0;P<G->Count;P++){
        bool Changed=false;
        for(size_t I=0;I<G->Count;I++)if(!Drop[I]){
            const xvalue* Ds=xrtValueObjectGet(G->Nodes[I].Row,XRT_STR_LITERAL("dependencies"));
            for(size_t J=0;J<xrtValueCount(Ds);J++){
                size_t K=MdoGraphFind(G,MdoExtensionText(xrtValueArrayGet(Ds,J),"id",MDO_EXTENSION_REF_BYTES));
                if(K!=SIZE_MAX&&Drop[K]){Drop[K]=false;Changed=true;}
            }
        }
        if(!Changed)break;
    }
    bool Ok=true;
    for(size_t I=0;Ok&&I<G->Count;I++)if(Selected[I]){
        xvalue* Item=xrtValueClone(G->Nodes[I].Row);
        Ok=Item&&MdoExtPut(Item,"operation",Drop[I]?"remove":"flags")&&xrtValueArrayAppend(Items,Item);
        xrtValueRelease(Item);
    }
    xrtFree(Drop);return (Ok&&xrtValueCount(Items))||MdoExtError(Error,"No installed members of this suite");
}
static bool MdoSuiteRecord(xvalue* After,const xvalue* Before,cstr Key,cstr Suite,bool Member,bool Detach,bool Old){
    const xvalue* Prior=xrtValueObjectGet(Before,xrtStrView(Key)),*Previous=MdoSuiteOwners(Prior);
    xvalue* R=xrtValueObjectGet(After,xrtStrView(Key));
    if(!R)return true;
    if(!Previous&&(!Suite||!Member))return true;
    xvalue* Owners=Previous?xrtValueClone(Previous):xrtValueObject();bool Ok=Owners!=NULL;
    bool Managed=!Old||MdoGraphBool(Prior,"suite_managed",false);
    if(Ok&&Suite&&Member){
        if(Detach)xrtValueObjectRemove(Owners,xrtStrView(Suite));
        else Ok=xrtValueObjectSetNew(Owners,xrtStrView(Suite),xrtValueBool(true));
    }
    if(Ok&&xrtValueCount(Owners))Ok=xrtValueObjectSet(R,XRT_STR_LITERAL("suite_owners"),Owners)&&
        xrtValueObjectSetNew(R,XRT_STR_LITERAL("suite_managed"),xrtValueBool(Managed));
    else if(Ok){xrtValueObjectRemove(R,XRT_STR_LITERAL("suite_owners"));xrtValueObjectRemove(R,XRT_STR_LITERAL("suite_managed"));}
    xrtValueRelease(Owners);return Ok;
}
static bool MdoSuiteValid(cstr Id){
    return MdoExtensionDirectoryId(Id)&&strlen(Id)<=64&&MdoVersionSpan(Id,"abcdefghijklmnopqrstuvwxyz0123456789.-_")==strlen(Id);
}
static xvalue* MdoSuiteRead(cstr Id){
    char* Path=MdoSuiteValid(Id)?xrtFormat("suites/%s/suite.json",Id):NULL;
    xvalue* S=Path?MdoExtReadJson(Path,MDO_EXTENSION_MANIFEST_BYTES,false):NULL;xrtFree(Path);
    cstr Name=MdoExtensionText(S,"name",160),Self=MdoExtensionText(S,"id",64);
    const xvalue* C=xrtValueObjectGet(S,XRT_STR_LITERAL("components"));
    bool Ok=Name&&*Name&&Self&&!strcmp(Self,Id)&&xrtValueType(C)==XVALUE_ARRAY&&xrtValueCount(C)&&xrtValueCount(C)<=32;
    for(size_t I=0;Ok&&I<xrtValueCount(C);I++){
        const xvalue* Item=xrtValueArrayGet(C,I);cstr Ref=MdoExtensionText(Item,"id",MDO_EXTENSION_REF_BYTES);
        Ok=MdoExtensionRefValid(Ref)&&MdoExtensionText(Item,"name",160);
        for(size_t J=0;Ok&&J<I;J++)if(!strcmp(Ref,MdoExtensionText(xrtValueArrayGet(C,J),"id",MDO_EXTENSION_REF_BYTES)))Ok=false;
    }
    if(!Ok){xrtValueRelease(S);return NULL;}return S;
}
xvalue* MdoExtensionsSuites(char Error[512]){
    xvalue* Out=xrtValueObject();xdir D=MdoHomeOpenDirectory("suites",XDIR_STAT);xdirentry E;xdirnext Next=XDIR_NEXT_END;
    bool Ok=Out&&(D||MdoExtMissing());
    while(Ok&&D&&(Next=xrtDirNext(D,&E))==XDIR_NEXT_ITEM){
        if(!(E.Flags&XDIR_ENTRY_UTF8)||E.Info.Type!=XFILE_TYPE_DIRECTORY||!E.Name.Size||E.Name.Size>64)continue;
        char Id[65];memcpy(Id,E.Name.Data,E.Name.Size);Id[E.Name.Size]=0;
        xvalue* S=MdoSuiteRead(Id);
        if(S){
            xrtValueObjectRemove(S,XRT_STR_LITERAL("installed"));
            Ok=xrtValueCount(Out)<128&&xrtValueObjectSet(Out,xrtStrView(Id),S);
        }
        xrtValueRelease(S);
    }
    if(Next==XDIR_NEXT_ERROR)Ok=false;
    if(D&&!xrtDirClose(D))Ok=false;
    xrtMutexLock(MdoExtLock);xvalue* State=MdoExtReadJson(MDO_EXT_STATE,MDO_EXT_STATE_LIMIT,true);
    for(size_t I=0;Ok&&I<xrtValueCount(State);I++){
        const xvalue* R=xrtValueObjectAt(State,I,NULL),*Owners=MdoSuiteOwners(R);cstr Ref=MdoExtensionText(R,"logical_id",MDO_EXTENSION_REF_BYTES);
        for(size_t J=0;Ok&&Ref&&J<xrtValueCount(Owners);J++){
            xstrview K;xrtValueObjectAt(Owners,J,&K);
            if(!xrtValueObjectHas(Out,K))Ok=xrtValueObjectSetNew(Out,K,xrtValueObject());
            xvalue* S=xrtValueObjectGet(Out,K);
            if(Ok&&!xrtValueObjectHas(S,XRT_STR_LITERAL("installed")))Ok=xrtValueObjectSetNew(S,XRT_STR_LITERAL("installed"),xrtValueArray());
            Ok=Ok&&xrtValueArrayAppendNew(xrtValueObjectGet(S,XRT_STR_LITERAL("installed")),xrtValueString(xrtStrView(Ref)));
        }
    }
    xrtMutexUnlock(MdoExtLock);Ok=Ok&&State;xrtValueRelease(State);
    if(!Ok){xrtValueRelease(Out);MdoExtError(Error,"Cannot enumerate extension suites");return NULL;}return Out;
}
static bool MdoSuiteAdd(xvalue* Packages,const xvalue* Row,char Error[512]){
    cstr Id=MdoExtensionText(Row,"id",MDO_EXTENSION_REF_BYTES),Hash=MdoExtensionText(Row,"sha256",64);
    if(!Id||!Hash)return false;
    for(size_t I=0;I<xrtValueCount(Packages);I++){
        const xvalue* P=xrtValueArrayGet(Packages,I);
        if(!strcmp(Id,MdoExtensionText(P,"id",MDO_EXTENSION_REF_BYTES))){
            cstr Work=MdoExtensionText(P,"xid",32),Other=MdoExtensionText(Row,"xid",32);
            return (Work&&Other&&!strcmp(Work,Other)&&!strcmp(Hash,MdoExtensionText(P,"sha256",64)))||
                MdoExtError(Error,"Two suite components require different packages for the same ID");
        }
    }
    return xrtValueCount(Packages)<MDO_EXT_PLAN_LIMIT&&xrtValueArrayAppend(Packages,Row);
}
static bool MdoSuiteArchive(cstr Suite,const xvalue* C,xvalue* Packages,xcancel* Cancel,char Error[512]){
    cstr File=MdoExtensionText(C,"archive",96),Id=MdoExtensionText(C,"id",MDO_EXTENSION_REF_BYTES),Sha=MdoExtensionText(C,"sha256",64);
    if(!MdoExtensionDirectoryId(File)||!Sha||strlen(Sha)!=64)return MdoExtError(Error,"Expected a local ZIP filename and SHA-256");
    char* Path=xrtFormat("suites/%s/%s",Suite,File);xfile F=Path?MdoHomeOpenRead(Path):NULL;
    MdoZip Z={0};xvalue* Meta=F&&MdoZipOpen(&Z,F)?MdoExtensionZipManifest(&Z,Cancel):NULL,*P=xrtValueObject();
    char Digest[65],Key[65];uint64 Bytes=0;
    bool Ok=Meta&&P&&!strcmp(MdoExtensionText(Meta,"id",MDO_EXTENSION_REF_BYTES),Id)&&
        MdoExtensionSupportsPlatform(Meta,MdoExtensionRuntimePlatform())&&MdoExtFileDigest(F,Cancel,Digest,&Bytes)&&
        !strcmp(Digest,Sha)&&MdoExtValueHash(xrtValueObjectGet(C,XRT_STR_LITERAL("id")),Key);
    if(Ok){
        Key[32]=0;
        Ok=MdoExtPut(P,"id",Id)&&MdoExtPut(P,"kind",MdoExtensionText(Meta,"kind",32))&&
           MdoExtPut(P,"name",MdoExtensionText(Meta,"name",240))&&MdoExtPut(P,"xid",Key)&&MdoExtPut(P,"version_id",Key)&&
           MdoExtPut(P,"sha256",Sha)&&MdoExtPut(P,"suite_archive",Path)&&xrtValueObjectSetNew(P,XRT_STR_LITERAL("bytes"),xrtValueUInt(Bytes))&&
           xrtValueObjectSet(P,XRT_STR_LITERAL("manifest"),Meta)&&MdoSuiteAdd(Packages,P,Error);
    }
    xrtValueRelease(P);xrtValueRelease(Meta);MdoZipClose(&Z);if(F)xrtClose(F);xrtFree(Path);
    if(!Ok&&Error&&!Error[0])snprintf(Error,512,"Check the archive, manifest, platform and checksum for %s",Id);
    return Ok;
}
static bool MdoSuiteOnline(cstr Id,xvalue* Packages,xcancel* Cancel,char Error[512]){
    xvalue *Q=xrtValueObject(),*Resolved=NULL,*Remote=NULL;
    bool Ok=Q&&MdoExtPut(Q,"action","resolve")&&MdoExtPut(Q,"ref",Id)&&MdoExtPut(Q,"platform",MdoExtensionRuntimePlatform())&&
        MdoExtensionServiceRead(Q,Cancel,&Resolved,Error);
    cstr Version=MdoExtensionText(Resolved,"version_id",32);
    if(Ok)xrtValueObjectRemove(Q,XRT_STR_LITERAL("ref"));
    Ok=Ok&&Version&&MdoExtPut(Q,"action","plan")&&MdoExtPut(Q,"version_id",Version)&&MdoExtensionServiceRead(Q,Cancel,&Remote,Error);
    cstr Root=MdoExtensionText(Remote,"root",MDO_EXTENSION_REF_BYTES);uint64 Protocol=0;
    const xvalue* Rows=xrtValueObjectGet(Remote,XRT_STR_LITERAL("items"));
    Ok=Ok&&Root&&!strcmp(Id,Root)&&MdoExtGroupNumber(Remote,"dependency_protocol",&Protocol)&&Protocol==1&&xrtValueCount(Rows)<=128;
    bool Found=false;
    for(size_t I=0;Ok&&I<xrtValueCount(Rows);I++){
        const xvalue* Row=xrtValueArrayGet(Rows,I);cstr Ref=MdoExtensionText(Row,"id",MDO_EXTENSION_REF_BYTES);
        Ok=Ref&&!xrtValueObjectHas(Row,XRT_STR_LITERAL("suite_archive"))&&MdoSuiteAdd(Packages,Row,Error);
        if(Ok&&!strcmp(Ref,Id))Found=true;
    }
    xrtValueRelease(Q);xrtValueRelease(Resolved);xrtValueRelease(Remote);
    return Ok&&Found;
}
static bool MdoExtMakePlan(const xvalue*,const xvalue*,cstr,xvalue**,char[512]);
bool MdoExtensionsSuitePlan(const xvalue* Input,xcancel* Cancel,xvalue** Result,char Error[512]){
    cstr Id=MdoExtensionText(Input,"suite",64);*Result=NULL;
    if(!MdoSuiteValid(Id))return MdoExtError(Error,"Choose a suite ID");
    bool Remove=MdoGraphBool(Input,"uninstall",false);
    xvalue *S=Remove?NULL:MdoSuiteRead(Id),*Packages=xrtValueArray(),*Request=xrtValueObject();
    const xvalue *Cs=xrtValueObjectGet(S,XRT_STR_LITERAL("components")),*Choice=xrtValueObjectGet(Input,XRT_STR_LITERAL("selected"));
    xvalue* Rows=Remove?NULL:MdoExtensionsSnapshot(Error);
    bool Ok=Packages&&Request&&(Remove||(S&&Rows&&(!Choice||xrtValueType(Choice)==XVALUE_ARRAY)&&xrtValueCount(Choice)<=32));
    cstr Root=NULL;size_t Matched=0;
    for(size_t I=0;Ok&&I<xrtValueCount(Cs);I++){
        const xvalue* C=xrtValueArrayGet(Cs,I);cstr Ref=MdoExtensionText(C,"id",MDO_EXTENSION_REF_BYTES);
        bool Chosen=!Choice||!MdoGraphBool(C,"optional",false);
        for(size_t J=0;J<xrtValueCount(Choice);J++){
            xstrview V;if(xrtValueGetString(xrtValueArrayGet(Choice,J),&V)&&xrtStrEqual(V,xrtStrView(Ref))){Chosen=true;Matched++;break;}
        }
        if(!Chosen)continue;
        bool Ready=false;
        if(MdoGraphBool(C,"prerequisite",false)){
            for(size_t J=0;J<xrtValueCount(Rows);J++){
                const xvalue* R=xrtValueArrayGet(Rows,J);cstr Existing=MdoExtensionText(R,"id",MDO_EXTENSION_REF_BYTES);
                if(Existing&&!strcmp(Ref,Existing)&&MdoGraphBool(R,"effective_enabled",false))Ready=true;
            }
        }else if(!Root)Root=Ref;
        if(!Ready)Ok=xrtValueObjectHas(C,XRT_STR_LITERAL("archive"))?MdoSuiteArchive(Id,C,Packages,Cancel,Error):MdoSuiteOnline(Ref,Packages,Cancel,Error);
    }
    Ok=Ok&&Matched==xrtValueCount(Choice)&&MdoExtPut(Request,"action",Remove?"remove":"install")&&
        (Remove||(Root&&MdoExtPut(Request,"ref",Root)))&&MdoExtMakePlan(Request,Packages,Id,Result,Error);
    xrtValueRelease(Rows);xrtValueRelease(Packages);xrtValueRelease(Request);xrtValueRelease(S);
    if(!Ok&&Error&&!Error[0])MdoExtError(Error,"Select a supported suite and valid components");
    return Ok;
}
