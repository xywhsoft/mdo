/* Small atomic checkpoint next to the session journal. The journal and its
 * recovery token remain authoritative for the actual messages and effects. */
static bool MdoTurnPath(cstr Project, cstr Session, char Path[MDO_SESSION_PATH_CAPACITY])
{
    if (!MdoRunsIdValid(Project, MDO_PROJECT_ID_CAPACITY) ||
        !MdoRunsIdValid(Session, MDO_SESSION_ID_CAPACITY)) return false;
    int Size = snprintf(Path, MDO_SESSION_PATH_CAPACITY, "sessions/%s/%s/turn-recovery.json",
        Project, Session);
    return Size > 0 && (size_t)Size < MDO_SESSION_PATH_CAPACITY;
}

static bool MdoTurnText(const xvalue* Data, cstr Key, char* Dest, size_t Capacity)
{
    xstrview Text;
    if (!xrtValueGetString(xrtValueObjectGet(Data, xrtStrView(Key)), &Text) ||
        !Text.Size || Text.Size >= Capacity || memchr(Text.Data, 0, Text.Size)) return false;
    memcpy(Dest, Text.Data, Text.Size);
    Dest[Text.Size] = 0;
    return MdoRunsIdValid(Dest, Capacity);
}

static bool MdoTurnNumber(const xvalue* Data, cstr Key, uint64* Value)
{
    const xvalue* Number = xrtValueObjectGet(Data, xrtStrView(Key));
    int64 Signed;
    if (!Number) return false;
    if (xrtValueType(Number) == XVALUE_UINT) return xrtValueGetUInt(Number, Value);
    if (!xrtValueGetInt(Number, &Signed) || Signed < 0) return false;
    *Value = (uint64)Signed;
    return true;
}

static bool MdoTurnLedgerPath(cstr Project, cstr Session, char Path[MDO_SESSION_PATH_CAPACITY])
{
    if (!MdoRunsIdValid(Project, MDO_PROJECT_ID_CAPACITY) ||
        !MdoRunsIdValid(Session, MDO_SESSION_ID_CAPACITY)) return false;
    int Size = snprintf(Path, MDO_SESSION_PATH_CAPACITY, "sessions/%s/%s/turn-ledger.json",
        Project, Session);
    return Size > 0 && (size_t)Size < MDO_SESSION_PATH_CAPACITY;
}

/* The same codec validates live, archived and restored accounting. */
bool MdoTurnDecode(const xvalue* Data, MdoTurnRecovery* Turn)
{
    memset(Turn,0,sizeof(*Turn));
    uint64 Version, Calls, Limit, Resumes, Automatic;
    uint64 Retries = 0, StreamRetries = 0, ArgumentCorrections = 0, TokenLimit = 0;
    uint64 RetryBase = 0, AutomaticBase = 0, ChildStreams = 0, StreamBase = 0;
    bool Ok = Data && MdoTurnNumber(Data, "version", &Version) && Version == 1u &&
        MdoTurnText(Data, "id", Turn->Id, sizeof(Turn->Id)) &&
        MdoTurnText(Data, "run", Turn->Attempt, sizeof(Turn->Attempt)) &&
        MdoTurnText(Data, "state", Turn->State, sizeof(Turn->State)) &&
        MdoTurnText(Data, "action", Turn->Action, sizeof(Turn->Action)) &&
        MdoTurnText(Data, "reason", Turn->Reason, sizeof(Turn->Reason)) &&
        MdoTurnNumber(Data, "calls", &Calls) && Calls <= UINT32_MAX &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("retries")) ||
            (MdoTurnNumber(Data, "retries", &Retries) && Retries <= UINT32_MAX)) &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("stream_retries")) ||
            (MdoTurnNumber(Data, "stream_retries", &StreamRetries) && StreamRetries <= UINT32_MAX)) &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("argument_corrections")) ||
            (MdoTurnNumber(Data, "argument_corrections", &ArgumentCorrections) && ArgumentCorrections <= 1u)) &&
        MdoTurnNumber(Data, "limit", &Limit) && Limit <= UINT32_MAX &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("attempt_raw")) ||
            (MdoTurnNumber(Data, "attempt_raw", &Turn->Usage.Raw) &&
             MdoTurnNumber(Data, "attempt_effective", &Turn->Usage.Effective) &&
             MdoTurnNumber(Data, "attempt_unknown", &Turn->Usage.Unknown))) &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("tokens")) ||
            (MdoTurnNumber(Data, "tokens", &Turn->Tokens) &&
             MdoTurnNumber(Data, "estimated_tokens", &Turn->EstimatedTokens) &&
             Turn->EstimatedTokens <= Turn->Tokens &&
             MdoTurnNumber(Data, "token_limit", &TokenLimit) && TokenLimit <= 1000000000u)) &&
        MdoTurnNumber(Data, "resumes", &Resumes) && Resumes < UINT32_MAX &&
        MdoTurnNumber(Data, "automatic", &Automatic) && Automatic <= Resumes &&
        ((!xrtValueObjectGet(Data, XRT_STR_LITERAL("retry_base")) &&
          !xrtValueObjectGet(Data, XRT_STR_LITERAL("automatic_base")) &&
          !xrtValueObjectGet(Data, XRT_STR_LITERAL("child_streams"))) ||
            (MdoTurnNumber(Data, "retry_base", &RetryBase) && RetryBase <= Retries &&
             MdoTurnNumber(Data, "automatic_base", &AutomaticBase) && AutomaticBase <= Automatic &&
             MdoTurnNumber(Data, "child_streams", &ChildStreams) && ChildStreams <= StreamRetries)) &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("stream_base")) ||
            (MdoTurnNumber(Data, "stream_base", &StreamBase) && StreamBase <= StreamRetries - ChildStreams)) &&
        MdoTurnNumber(Data, "retry_at", &Turn->RetryAt) &&
        MdoTurnNumber(Data, "sequence", &Turn->Sequence) &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("first_event")) ||
            MdoTurnNumber(Data, "first_event", &Turn->EventFloor)) &&
        (!xrtValueObjectGet(Data, XRT_STR_LITERAL("repeat")) ||
            (MdoTurnText(Data, "repeat", Turn->Repeat, sizeof(Turn->Repeat)) &&
             strlen(Turn->Repeat)==64 && strspn(Turn->Repeat,"0123456789abcdef")==64)) &&
        (!Turn->RetryAt || (MdoTurnText(Data, "guard", Turn->Guard, sizeof(Turn->Guard)) &&
            strlen(Turn->Guard) == 64u && strspn(Turn->Guard,"0123456789abcdef")==64u));
    if (!Ok) {
        memset(Turn, 0, sizeof(*Turn));
        return false;
    }
    Turn->Calls = (uint32)Calls;
    Turn->Retries = (uint32)Retries;
    Turn->StreamRetries = (uint32)StreamRetries;
    Turn->ArgumentCorrections = (uint32)ArgumentCorrections;
    Turn->Limit = (uint32)Limit;
    Turn->TokenLimit = (uint32)TokenLimit;
    Turn->Resumes = (uint32)Resumes;
    Turn->Automatic = (uint32)Automatic;
    Turn->RetryBase = (uint32)RetryBase;
    Turn->AutomaticBase = (uint32)AutomaticBase;
    Turn->ChildStreams = (uint32)ChildStreams;
    Turn->StreamBase = (uint32)StreamBase;
    return true;
}

bool MdoTurnRead(cstr Project, cstr Session, MdoTurnRecovery* Turn)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Bytes[1024];
    xfileinfo Info;
    bool Exists;
    memset(Turn, 0, sizeof(*Turn));
    if (!MdoTurnPath(Project, Session, Path) || !MdoHomeExternalStat(Path, &Exists, &Info)) return false;
    bool Fallback=!Exists;
    if (Fallback) {
        if (!MdoTurnLedgerPath(Project,Session,Path) || !MdoHomeExternalStat(Path,&Exists,&Info)) return false;
        if (!Exists) return true; /* Old sessions without a persisted budget. */
    }
    if (Info.Type != XFILE_TYPE_FILE) return false;
    /* The checkpoint may be replaced between the path check and open.
     * Bound the read by the generation we actually opened. */
    xfile File = MdoHomeOpenRead(Path);
    if (!File) return false;
    bool Read = xrtFileStat(File, &Info) && Info.Type == XFILE_TYPE_FILE &&
        (Info.Available & XFILE_INFO_SIZE) && Info.Size && Info.Size < sizeof(Bytes) &&
        xrtReadFull(File, Bytes, (size_t)Info.Size, NULL);
    if (!xrtClose(File)) Read = false;
    if (!Read) return false;
    xvalue* Data = xrtJsonParse(xrtStrViewN(Bytes, (size_t)Info.Size));
    bool Ok=MdoTurnDecode(Data,Turn);
    xrtValueRelease(Data);
    if (Ok && Fallback) {
        Turn->RetryAt=0;
        Turn->Guard[0]=0;
        if (!strcmp(Turn->State,"waiting") || !strcmp(Turn->State,"running"))
            MdoTurnDisposition(Turn,"paused","continue","automatic_paused");
    }
    return Ok;
}

static int MdoTurnEncode(const MdoTurnRecovery* Turn, char Buffer[1024])
{
    /* Only validated identifiers, local classification constants and counters.
     * Never persist model output, exception text, credentials or tool arguments. */
    if (!MdoRunsIdValid(Turn->Id, sizeof(Turn->Id)) ||
        !MdoRunsIdValid(Turn->Attempt, sizeof(Turn->Attempt)) ||
        !MdoRunsIdValid(Turn->State, sizeof(Turn->State)) ||
        !MdoRunsIdValid(Turn->Action, sizeof(Turn->Action)) ||
        !MdoRunsIdValid(Turn->Reason, sizeof(Turn->Reason))) return 0;
    int Size = snprintf(Buffer, 1024,
        "{\"version\":1,\"id\":\"%s\",\"run\":\"%s\",\"state\":\"%s\","
        "\"action\":\"%s\",\"reason\":\"%s\",\"calls\":%u,\"limit\":%u,"
        "\"tokens\":%llu,\"estimated_tokens\":%llu,\"token_limit\":%u,"
        "\"attempt_raw\":%llu,\"attempt_effective\":%llu,\"attempt_unknown\":%llu,"
        "\"retry_base\":%u,\"automatic_base\":%u,\"child_streams\":%u,\"stream_base\":%u,"
        "\"retries\":%u,\"stream_retries\":%u,\"argument_corrections\":%u,\"resumes\":%u,\"automatic\":%u,\"retry_at\":%llu,\"sequence\":%llu,\"first_event\":%llu,\"guard\":\"%s\"%s%s%s}\n",
        Turn->Id, Turn->Attempt, Turn->State, Turn->Action, Turn->Reason,
        Turn->Calls, Turn->Limit, (unsigned long long)Turn->Tokens,
        (unsigned long long)Turn->EstimatedTokens, Turn->TokenLimit,
        (unsigned long long)Turn->Usage.Raw, (unsigned long long)Turn->Usage.Effective,
        (unsigned long long)Turn->Usage.Unknown,
        Turn->RetryBase, Turn->AutomaticBase, Turn->ChildStreams, Turn->StreamBase,
        Turn->Retries, Turn->StreamRetries, Turn->ArgumentCorrections, Turn->Resumes, Turn->Automatic,
        (unsigned long long)Turn->RetryAt, (unsigned long long)Turn->Sequence, (unsigned long long)Turn->EventFloor, Turn->Guard,
        Turn->Repeat[0] ? ",\"repeat\":\"" : "", Turn->Repeat, Turn->Repeat[0] ? "\"" : "");
    return Size > 0 && Size < 1024 ? Size : 0;
}

/* Timers and route fingerprints belong only to the originating execution. */
bool MdoTurnPortable(const MdoTurnRecovery* Source, char Buffer[1024])
{
    MdoTurnRecovery Turn=*Source;
    if (Turn.RetryAt || !strcmp(Turn.State,"running"))
        MdoTurnDisposition(&Turn,"paused","continue","automatic_paused");
    Turn.RetryAt=0;
    Turn.Guard[0]=0;
    return MdoTurnEncode(&Turn,Buffer)>0;
}

static bool MdoTurnSave(cstr Project, cstr Session, const MdoTurnRecovery* Turn)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Buffer[1024];
    if (!MdoTurnPath(Project,Session,Path)) return false;
    /* Keep an independent, inert accounting copy. A missing primary must
     * not reset an active turn to an unmetered pre-upgrade session. */
    char Ledger[MDO_SESSION_PATH_CAPACITY];
    if (!MdoTurnLedgerPath(Project,Session,Ledger) || !MdoTurnPortable(Turn,Buffer) ||
        !MdoHomeAtomicWrite(Ledger,Buffer,strlen(Buffer),false)) return false;
    int Size=MdoTurnEncode(Turn,Buffer);
    return Size && MdoHomeAtomicWrite(Path,Buffer,(size_t)Size,false);
}

/* Called under the exclusive session reservation, only after the journal
 * has committed an explicit abandon. A stale timer also fails the token check. */
void MdoTurnAbandoned(cstr Project, cstr Session, uint64 Sequence)
{
    MdoTurnRecovery Turn;
    if (MdoTurnRead(Project, Session, &Turn) && Turn.Id[0] &&
        (!Turn.Sequence || Turn.Sequence == Sequence)) {
        MdoTurnDisposition(&Turn, "abandoned", "none", "user_abandoned");
        (void)MdoTurnSave(Project, Session, &Turn);
    }
    xrtClearError();
}

/* Only a completed rejection with an empty pending-call set can leave
 * the worker and be resumed by the queue. Bind a timer to the exact
 * ledger, effective model route and permission profile it was issued for. */
static bool MdoTurnGuard(MdoAgentSession* Agent, cstr Token, const MdoSessionInfo* Target, char Guard[65])
{
    MdoAgentSessionInfo Info = {.Size = sizeof(Info)};
    uint8 Route[XRT_SHA256_SIZE], Bytes[XRT_SHA256_SIZE];
    if (!Token || !*Token || !MdoAgentSessionGetInfo(Agent, &Info)) return false;
    if (Target) {
        Info.ModelId = Target->ModelId;
        Info.Protocol = Target->Protocol;
        Info.ReasoningEffort = Target->ReasoningEffort;
    }
    if (!MdoAgentSessionRecoveryRoute(Agent, Info.ModelId, Info.Protocol,
        Info.ReasoningEffort, Target != NULL, Route)) return false;
    xsha256 Hash;
    xrtSha256Init(&Hash);
    xrtSha256Update(&Hash, Route, sizeof(Route));
    cstr Values[] = {Token, Info.AgentId, Info.ModelId, Info.ReasoningEffort, Info.PermissionProfile};
    for (size_t i = 0; i < sizeof(Values) / sizeof(Values[0]); ++i) {
        cstr Value = Values[i] ? Values[i] : "";
        xrtSha256Update(&Hash, Value, strlen(Value) + 1u);
    }
    if (!xrtSha256Final(&Hash, Bytes)) return false;
    static const char Hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(Bytes); ++i) {
        Guard[i*2] = Hex[Bytes[i] >> 4];
        Guard[i*2+1] = Hex[Bytes[i] & 15u];
    }
    Guard[64] = 0;
    return true;
}

static void MdoTurnSchedule(MdoSession* Session, const MdoSessionInfo* Info,
    MdoTurnRecovery* Turn, const xwork_error* Failure)
{
    const xllm_error* Model = &Failure->tModelError;
    /* Never resubmit a pending upstream operation or an uncertain timeout.
     * Retained requests already own their transport retries. */
    if (strcmp(Turn->Action, "retry_model") || !Turn->Sequence ||
        (Turn->Limit && Turn->Calls >= Turn->Limit) || Turn->Automatic - Turn->AutomaticBase >= 3u ||
        (Turn->TokenLimit && Turn->Tokens >= Turn->TokenLimit) ||
        !MdoTurnCanRetry(Turn, MdoRecoveryRetryLimit()) ||
        Model->tDiagnostics.bModelDataDelivered ||
        (Model->iHttpStatus != 429 && (Model->iHttpStatus < 500 || Model->iHttpStatus >= 600)) ||
        !strcmp(Turn->Reason, "timeout")) return;
    xwork_error Error;
    xworkErrorInit(&Error);
    MdoAgentSession* Agent = MdoSessionAgentRef(Session);
    if (!Agent) return;
    xwork_recovery_snapshot* Snapshot = MdoAgentSessionRecoverySnapshot(Agent, &Error);
    if (Snapshot && !xworkRecoverySnapshotCount(Snapshot)) {
        MdoConversationPageInfo Page = {0};
        MdoSessionEventSnapshot* Events = MdoSessionConversationPage(Info->ProjectId, Info->Id,
            0u, 0u, NULL, 1u, &Page, &Error);
        char Token[MDO_AGENT_RECOVERY_TOKEN_CAPACITY];
        char Initial[65];
        MdoAgentSessionInfo Original = {.Size = sizeof(Original)};
        bool Known = MdoAgentSessionGetInfo(Agent, &Original);
        bool Changed = Known && (strcmp(Original.ModelId, Info->ModelId) ||
            Original.Protocol != Info->Protocol || strcmp(Original.ReasoningEffort, Info->ReasoningEffort));
        if (Known && Events && Page.StableEpoch && MdoTurnGuard(Agent, "admission", NULL, Initial) &&
            !strcmp(Turn->Guard, Initial) &&
            MdoAgentRecoverySnapshotToken(Snapshot, true, Turn->Sequence, Page.Epoch, Token) &&
            MdoTurnGuard(Agent, Token, Changed ? Info : NULL, Turn->Guard)) {
            uint64 Delay = 15000u << (2u * (Turn->Automatic - Turn->AutomaticBase));
            /* Spread simultaneous reconnects without weakening Retry-After. */
            Delay += ((uint64)(uint8)Turn->Guard[0] * 31u + (uint8)Turn->Guard[1]) % 1500u;
            if (Delay < Model->tDiagnostics.uRetryAfterMs) Delay = Model->tDiagnostics.uRetryAfterMs;
            /* A rejected request can hand the same turn to an explicitly
             * selected distinct model. Its new guard is rechecked at dispatch. */
            Turn->RetryAt = (uint64)MdoUtcUs() + (Changed ? 0u : Delay * 1000u);
        }
        MdoSessionEventSnapshotRelease(Events);
    }
    xworkRecoverySnapshotRelease(Snapshot);
    MdoAgentSessionRelease(Agent);
    xrtClearError();
}

bool MdoTurnScheduled(const MdoTurnRecovery* Turn)
{
    return Turn->RetryAt && Turn->Sequence && strlen(Turn->Guard) == 64u &&
        !strcmp(Turn->State, "waiting") && !strcmp(Turn->Action, "retry_model") &&
        (!Turn->TokenLimit || Turn->Tokens < Turn->TokenLimit) &&
        Turn->Automatic - Turn->AutomaticBase < 3u && MdoTurnCanRetry(Turn, MdoRecoveryRetryLimit()) && (!Turn->Limit || Turn->Calls < Turn->Limit);
}

static bool MdoTurnBegin(MdoRunInfo* Run, MdoAgentSession* Agent, const MdoRunStartOptions* Options, xwork_error* Error)
{
    MdoTurnRecovery* Turn = &Run->Turn;
    if (Options->Resume) {
        if (!MdoTurnRead(Run->ProjectId, Run->SessionId, Turn)) {
            MdoRunsError(Error, XWORK_ERROR_IO, "cannot read the conversation turn checkpoint");
            return false;
        }
        if (Options->ExpectedAttempt && strcmp(Turn->Attempt, Options->ExpectedAttempt)) {
            MdoRunsError(Error, XWORK_ERROR_POLICY, "another attempt already owns this turn");
            return false;
        }
        if (Options->TimerRecovery) {
            char Guard[65];
            if (!Options->AutomaticRecovery || !Options->ExpectedAttempt || !MdoTurnScheduled(Turn) ||
                Turn->RetryAt > (uint64)MdoUtcUs() ||
                !MdoTurnGuard(Agent, Options->RecoveryToken, NULL, Guard) || strcmp(Turn->Guard, Guard)) {
                MdoRunsError(Error, XWORK_ERROR_POLICY, "the scheduled recovery condition changed");
                return false;
            }
        }
        if (Turn->Id[0]) {
            ++Turn->Resumes;
            if (Options->AutomaticRecovery) ++Turn->Automatic;
        }
    }
    if (!Turn->Id[0]) {
        /* Service clients observe one logical turn across worker restarts. */
        snprintf(Turn->Id, sizeof(Turn->Id), "%s",
            MdoServiceReservedRun(Options->QueueItemId) ? Options->QueueItemId : Run->Id);
        xwork_error ReplayError;
        MdoSessionEventSnapshot* Events=MdoSessionEventReplay(Run->ProjectId, Run->SessionId, 0, 1, &ReplayError);
        Turn->EventFloor=Events ? MdoSessionEventSnapshotLatestId(Events)+1u : 1u;
        if (Events) MdoSessionEventSnapshotRelease(Events);
        else xrtClearError();
    }
    snprintf(Turn->Attempt, sizeof(Turn->Attempt), "%s", Run->Id);
    memset(&Turn->Usage,0,sizeof(Turn->Usage));
    Turn->Sequence = 0u;
    Turn->Guard[0] = 0;
    if (!MdoTurnGuard(Agent, "admission", NULL, Turn->Guard)) xrtClearError();
    MdoTurnDisposition(Turn, "running", "none", "none");
    return true;
}
