/* External IDs resolve exclusively to the output of a visible job. A
 * component supplied by the caller never becomes an arbitrary file path. */
static bool MdoServiceTextPage(cstr Id, uint64 Offset, uint64 Total, xvalue** Result,
    MdoOperationFailure* Failure)
{
    if (Offset>=Total || Offset>INT64_MAX)
        return MdoServiceInvalid(Failure,"Offset is outside this artifact");
    char Path[128];
    snprintf(Path,sizeof(Path),"service/jobs/%s/output.txt",Id);
    xfileinfo Info;
    bool Exists=false;
    if (!MdoHomeExternalStat(Path,&Exists,&Info) || !Exists ||
        Info.Type!=XFILE_TYPE_FILE || Info.Size!=Total) return MdoServiceMissing(Failure);
    size_t Count=Total-Offset>65536u ? 65536u : (size_t)(Total-Offset);
    size_t Read=Count+(Offset+Count<Total ? 1u : 0u);
    char* Bytes=xrtMalloc(Read);
    xfile File=Bytes ? MdoHomeOpenRead(Path) : NULL;
    bool Ok=File && xrtSeek(File,(int64)Offset,XSEEK_START,NULL) && xrtReadFull(File,Bytes,Read,NULL);
    if (File && !xrtClose(File)) Ok=false;
    if (Ok) {
        if (Read>Count) while (Count && ((unsigned char)Bytes[Count]&0xc0u)==0x80u) --Count;
        if (!Count || !xrtUtf8Valid(xrtStrViewN(Bytes,Count),NULL))
            Ok=MdoServiceInvalid(Failure,"Use the returned UTF-8 page boundary");
    }
    if (Ok) {
        *Result=xrtValueObject();
        Ok=*Result && SdkPut(*Result,"artifact_id",Id) && SdkPutUInt(*Result,"bytes",Total) &&
            SdkPutUInt(*Result,"offset",Offset) &&
            (Offset+Count==Total || SdkPutUInt(*Result,"next_offset",Offset+Count)) &&
            xrtValueObjectSetNew(*Result,XRT_STR_LITERAL("text"),xrtValueString(xrtStrViewN(Bytes,Count)));
    }
    xrtFree(Bytes);
    return Ok;
}

bool MdoServiceArtifact(MdoServiceRequest* R, cstr Id, xvalue** Result, MdoOperationFailure* Failure)
{
    xvalue* Query=MdoServiceQuery(R->Target.Query,"offset",Failure);
    if (!Query) return false;
    uint64 Offset=0;
    bool Valid=MdoServiceDecimal(SdkField(Query,"offset"),&Offset);
    xrtValueRelease(Query);
    if (!Valid) return MdoServiceInvalid(Failure,"Expected a byte offset");
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&R->Caller,MDO_SERVICE_READ|MDO_SERVICE_FILES,false,false,Failure)) return false;
    xvalue* View=NULL;
    uint64 Native;
    bool Ok=MdoServiceRunRead(&T,Id,&View,&Native,Failure);
    const xvalue* Output=SdkGet(View,"output");
    if (Ok && (!MdoServiceBool(Output,"truncated") || !SdkField(Output,"artifact_id") ||
        strcmp(Id,SdkField(Output,"artifact_id")))) Ok=MdoServiceMissing(Failure);
    if (Ok) Ok=MdoServiceTextPage(Id,Offset,MdoServiceNumber(Output,"bytes"),Result,Failure);
    xrtValueRelease(View);
    MdoServiceEnd(&T);
    return Ok;
}
