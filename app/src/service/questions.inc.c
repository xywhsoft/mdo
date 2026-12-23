/* Business questions deliberately have no connection to approval tokens. */
static bool MdoServiceQuestions(const MdoServicePrincipal* P, cstr Session, uint64 Native,
    xvalue** Result)
{
    *Result=xrtValueObject();
    xvalue* Rows=xrtValueArray();
    MdoAskInfo* Items=xrtCalloc(MDO_ASK_PENDING_MAX,sizeof(*Items));
    size_t Count=0;
    bool Ok=*Result && Rows && Items &&
        (!Native || MdoAskList(P->Project,Session,Items,MDO_ASK_PENDING_MAX,&Count));
    for (size_t i=0; Ok && i<Count; ++i) {
        MdoAskInfo* Q=&Items[i];
        if (Q->RunId!=Native) continue;
        xvalue* Row=xrtValueObject(), *Options=xrtValueArray();
        Ok=Row && Options;
        for (size_t j=0; Ok && j<Q->OptionCount; ++j)
            Ok=xrtValueArrayAppendNew(Options,SdkString(Q->Options[j]));
        Ok=Ok && SdkPutUInt(Row,"id",Q->Id) && SdkPut(Row,"question",Q->Question) &&
            SdkPutUInt(Row,"created_at",(uint64)Q->CreatedAt) && SdkPutUInt(Row,"expires_at",(uint64)Q->ExpiresAt) &&
            xrtValueObjectSet(Row,XRT_STR_LITERAL("options"),Options) && xrtValueArrayAppend(Rows,Row);
        xrtValueRelease(Row);
        xrtValueRelease(Options);
    }
    xrtFree(Items);
    Ok=Ok && xrtValueObjectSet(*Result,XRT_STR_LITERAL("items"),Rows);
    xrtValueRelease(Rows);
    return Ok;
}

static bool MdoServiceAnswer(MdoServiceTransaction* T, MdoServiceRequest* R, cstr Session,
    uint64 Native, uint64 Id, xvalue** Result, MdoOperationFailure* Failure)
{
    cstr Answer=SdkField(R->Input,"answer");
    if (!MdoServiceFields(R->Input,"answer") || !Answer || !Answer[0] || strlen(Answer)>=MDO_ASK_ANSWER_CAPACITY)
        return MdoServiceInvalid(Failure,"Expected 1 to 1024 UTF-8 bytes in answer");
    if (!MdoServiceIntent(T,R,"answer",Failure)) return false;
    if (!MdoServiceBool(T->Intent,"answered")) {
        if (!Native) return MdoServiceMissing(Failure);
        if (!T->Repeated && !MdoServiceSaveIntent(T,Failure)) return false;
        xwork_error Error={0};
        if (!MdoAskAnswerForRun(T->Principal->Project,Session,Native,Id,Answer,&Error)) {
            if (Error.eCode==XWORK_ERROR_CONTEXT) return MdoServiceUnavailable(Failure);
            return MdoServiceMissing(Failure);
        }
        Failure->MayHaveExecuted=true;
        if (!MdoServicePutBool(T->Intent,"answered",true) || !MdoServiceSaveIntent(T,Failure)) return false;
    }
    *Result=xrtValueObject();
    return *Result && SdkPutUInt(*Result,"id",Id) && MdoServicePutBool(*Result,"answered",true);
}

static bool MdoServiceQuestionResource(MdoServiceRequest* R, cstr Run, xstrview Tail,
    xvalue** Result, MdoOperationFailure* Failure)
{
    bool Answer=R->Head->MethodCode==XHTTP_METHOD_POST;
    if (R->Target.Query.Size) return MdoServiceInvalid(Failure,"Unexpected question query");
    uint64 Id=0;
    if (Answer) {
        size_t At=sizeof("/questions/")-1;
        if (Tail.Size<=At || Tail.Data[At]<'1' || Tail.Data[At]>'9') return MdoServiceMissing(Failure);
        while (At<Tail.Size && Tail.Data[At]>='0' && Tail.Data[At]<='9') {
            Id=Id*10u+Tail.Data[At++]-'0';
            if (Id>UINT64_C(9007199254740991)) return MdoServiceMissing(Failure);
        }
        if (!xrtStrEqual(xrtStrViewN(Tail.Data+At,Tail.Size-At),XRT_STR_LITERAL("/answer")))
            return MdoServiceMissing(Failure);
    } else if (!xrtStrEqual(Tail,XRT_STR_LITERAL("/questions"))) return MdoServiceMissing(Failure);
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&R->Caller,Answer ? MDO_SERVICE_ANSWER : MDO_SERVICE_READ,Answer,false,Failure)) return false;
    xvalue* View=NULL;
    uint64 Native;
    bool Ok=MdoServiceRunRead(&T,Run,&View,&Native,Failure);
    if (Ok) {
        cstr Session=SdkField(View,"session_id");
        Ok=Answer ? MdoServiceAnswer(&T,R,Session,Native,Id,Result,Failure) :
            MdoServiceQuestions(&R->Caller,Session,Native,Result);
    }
    xrtValueRelease(View);
    MdoServiceEnd(&T);
    return Ok;
}
