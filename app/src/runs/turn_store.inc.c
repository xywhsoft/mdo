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

bool MdoTurnRead(cstr Project, cstr Session, MdoTurnRecovery* Turn)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Bytes[1024];
    xfileinfo Info;
    bool Exists;
    memset(Turn, 0, sizeof(*Turn));
    if (!MdoTurnPath(Project, Session, Path) || !MdoHomeExternalStat(Path, &Exists, &Info)) return false;
    if (!Exists) return true; /* Pre-upgrade history. */
    if (Info.Type != XFILE_TYPE_FILE || !(Info.Available & XFILE_INFO_SIZE) ||
        !Info.Size || Info.Size >= sizeof(Bytes)) return false;
    xfile File = MdoHomeOpenRead(Path);
    if (!File) return false;
    bool Read = xrtReadFull(File, Bytes, (size_t)Info.Size, NULL);
    xrtClose(File);
    if (!Read) return false;
    xvalue* Data = xrtJsonParse(xrtStrViewN(Bytes, (size_t)Info.Size));
    uint64 Version, Calls, Limit, Resumes, Automatic;
    bool Ok = Data && MdoTurnNumber(Data, "version", &Version) && Version == 1u &&
        MdoTurnText(Data, "id", Turn->Id, sizeof(Turn->Id)) &&
        MdoTurnText(Data, "run", Turn->Attempt, sizeof(Turn->Attempt)) &&
        MdoTurnText(Data, "state", Turn->State, sizeof(Turn->State)) &&
        MdoTurnText(Data, "action", Turn->Action, sizeof(Turn->Action)) &&
        MdoTurnText(Data, "reason", Turn->Reason, sizeof(Turn->Reason)) &&
        MdoTurnNumber(Data, "calls", &Calls) && Calls <= UINT32_MAX &&
        MdoTurnNumber(Data, "limit", &Limit) && Limit <= UINT32_MAX &&
        MdoTurnNumber(Data, "resumes", &Resumes) && Resumes < UINT32_MAX &&
        MdoTurnNumber(Data, "automatic", &Automatic) && Automatic <= Resumes &&
        MdoTurnNumber(Data, "retry_at", &Turn->RetryAt) &&
        MdoTurnNumber(Data, "sequence", &Turn->Sequence);
    xrtValueRelease(Data);
    if (!Ok) {
        memset(Turn, 0, sizeof(*Turn));
        return false;
    }
    Turn->Calls = (uint32)Calls;
    Turn->Limit = (uint32)Limit;
    Turn->Resumes = (uint32)Resumes;
    Turn->Automatic = (uint32)Automatic;
    return true;
}

static bool MdoTurnSave(cstr Project, cstr Session, const MdoTurnRecovery* Turn)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Buffer[1024];
    /* Only validated identifiers, local classification constants and counters.
     * Never persist model output, exception text, credentials or tool arguments. */
    if (!MdoTurnPath(Project, Session, Path) || !MdoRunsIdValid(Turn->Id, sizeof(Turn->Id)) ||
        !MdoRunsIdValid(Turn->Attempt, sizeof(Turn->Attempt)) ||
        !MdoRunsIdValid(Turn->State, sizeof(Turn->State)) ||
        !MdoRunsIdValid(Turn->Action, sizeof(Turn->Action)) ||
        !MdoRunsIdValid(Turn->Reason, sizeof(Turn->Reason))) return false;
    int Size = snprintf(Buffer, sizeof(Buffer),
        "{\"version\":1,\"id\":\"%s\",\"run\":\"%s\",\"state\":\"%s\","
        "\"action\":\"%s\",\"reason\":\"%s\",\"calls\":%u,\"limit\":%u,"
        "\"resumes\":%u,\"automatic\":%u,\"retry_at\":%llu,\"sequence\":%llu}\n",
        Turn->Id, Turn->Attempt, Turn->State, Turn->Action, Turn->Reason,
        Turn->Calls, Turn->Limit, Turn->Resumes, Turn->Automatic,
        (unsigned long long)Turn->RetryAt, (unsigned long long)Turn->Sequence);
    return Size > 0 && (size_t)Size < sizeof(Buffer) &&
        MdoHomeAtomicWrite(Path, Buffer, (size_t)Size, false);
}

static bool MdoTurnBegin(MdoRunInfo* Run, const MdoRunStartOptions* Options, xwork_error* Error)
{
    MdoTurnRecovery* Turn = &Run->Turn;
    if (Options->Resume) {
        if (!MdoTurnRead(Run->ProjectId, Run->SessionId, Turn)) {
            MdoRunsError(Error, XWORK_ERROR_IO, "cannot read the conversation turn checkpoint");
            return false;
        }
        if (Turn->Id[0]) {
            ++Turn->Resumes;
            if (Options->AutomaticRecovery) ++Turn->Automatic;
        }
    }
    if (!Turn->Id[0]) snprintf(Turn->Id, sizeof(Turn->Id), "%s", Run->Id);
    snprintf(Turn->Attempt, sizeof(Turn->Attempt), "%s", Run->Id);
    Turn->Sequence = 0u;
    MdoTurnDisposition(Turn, "running", "none", "none");
    return true;
}
