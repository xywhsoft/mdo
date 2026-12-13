#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "write_admission.h"
#include "../../include/mdo/session_backup.h"
#include "../account/internal.h"

static bool MdoApiConnectionSend(MdoApiContext* Context, const void* pData,
    size_t Size)
{
    size_t Written = 0u;
    XS_HttpReq* pRequest = Context != NULL ? Context->Request : NULL;

    if ( pRequest == NULL || (pData == NULL && Size != 0u) ) return false;
    if ( Size == 0u ) return true;
    if ( Context->SendDeadline != 0u ) return MdoApiDownloadSend(Context, pData, Size);
    if ( pRequest->tls != NULL ) {
        return xrtTlsStreamSend(pRequest->tls, pData, Size, &Written) ==
            XTLS_OK && Written == Size;
    }
    return pRequest->tcp != NULL &&
        xrtNetStreamSend(pRequest->tcp, pData, Size) == XNET_RESULT_OK;
}

/* Only bounded, successful history reads are compressed. Small live updates
 * avoid codec overhead; xrt's gzip encoder is already part of the XS C SDK. */
static bool MdoApiConversationPath(xstrview Path)
{
    const char* Prefix = "/api/v1/projects/";
    const char* Suffix = "/conversation";
    size_t A = strlen(Prefix), B = strlen(Suffix);
    return Path.Size > A + B && !memcmp(Path.Data, Prefix, A) &&
        !memcmp(Path.Data + Path.Size - B, Suffix, B);
}
static bool MdoApiHistoryGzip(MdoApiContext* Context, uint16 Status, size_t Size)
{
    size_t Limit = MdoApiConversationPath(Context->Target.Path) ?
        MDO_API_CONVERSATION_RESPONSE_MAX_BYTES : MDO_API_RESPONSE_MAX_BYTES;
    if (Status != 200u || Size < 32768u || Size > Limit ||
        Context->Request->head->MethodCode != XHTTP_METHOD_GET) return false;
    xstrview Path = Context->Target.Path;
    const char* Suffixes[] = {"/conversation", "/events", "/turns"};
    bool History = false;
    for (size_t i = 0u; i < sizeof(Suffixes)/sizeof(Suffixes[0]); ++i) {
        size_t Length = strlen(Suffixes[i]);
        if (Path.Size >= Length && !memcmp(Path.Data+Path.Size-Length, Suffixes[i], Length)) History = true;
    }
    if (!History) return false;
    const xhttpfield* Field = NULL;
    if (xrtHttpFieldGetUnique(Context->Request->head->Fields, Context->Request->head->FieldCount,
            XRT_STR_LITERAL("Accept-Encoding"), &Field) != XHTTP_NEXT_ITEM) return false;
    xstrview Value = Field->Value;
    for (size_t At = 0u; At < Value.Size;) {
        size_t End = At;
        while (End < Value.Size && Value.Data[End] != ',') ++End;
        xstrview Coding = xrtStrTrim(xrtStrViewN(Value.Data+At, End-At));
        /* A simple explicit offer is enough. Parameterized encodings are
         * left uncompressed, including gzip;q=0 and ambiguous duplicates. */
        if (xrtStrCaseEqual(Coding, XRT_STR_LITERAL("gzip"))) return true;
        At = End + 1u;
    }
    return false;
}

static bool MdoApiReplyRaw(MdoApiContext* pContext, uint16 Status,
    const void* pBody, size_t BodySize, cstr Allow, cstr EntityTag,
    cstr ContentType, cstr ContentDisposition)
{
    char Head[1536];
    char Length[32];
    xhttpfield Fields[13];
    uint8* Compressed = NULL;
    char WriteToken[MDO_API_WRITE_TOKEN_CAPACITY];
    size_t FieldCount = 0u;
    size_t HeadSize = 0u;
    xstrview Reason;

    if ( pContext == NULL || pContext->Request == NULL ||
         pContext->Request->head == NULL ||
         (pBody == NULL && BodySize != 0u) ) return false;
    if(pContext->ApplicationResponse){
        MdoApplicationResponse* R=pContext->ApplicationResponse;
        if(BodySize>MDO_APPLICATION_RESPONSE_LIMIT||R->Body)return false;
        R->Body=xrtMalloc(BodySize+1);R->ContentType=xrtStrDup(ContentType?ContentType:"application/json; charset=utf-8");
        R->Revision=xrtStrDup(EntityTag?EntityTag:"");if(!R->Body||!R->ContentType||!R->Revision)return false;
        if(BodySize)memcpy(R->Body,pBody,BodySize);
        R->Body[BodySize]=0;R->Bytes=BodySize;R->Status=Status;return true;
    }
    if (pContext->HistoryGzip || MdoApiHistoryGzip(pContext, Status, BodySize)) {
        xdeflateconfig Config; size_t Size = 0u; xrtDeflateConfigInit(&Config);
        Config.Format = XDEFLATE_GZIP; Config.Level = 1; Config.OutputLimit = BodySize * 9u / 10u;
        Compressed = xrtDeflateAll((xbytesview){(const uint8*)pBody, BodySize}, &Config, &Size);
        if (Compressed) { pBody = Compressed; BodySize = Size; }
        else xrtClearError(); /* Incompressible data uses the original body. */
    }
    (void)snprintf(Length, sizeof(Length), "%llu",
        (unsigned long long)BodySize);
    Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("Content-Length"), xrtStrView(Length) };
    Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("Content-Type"),
        xrtStrView(ContentType != NULL ? ContentType :
            "application/json; charset=utf-8") };
    Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("Cache-Control"), XRT_STR_LITERAL("no-store") };
    if (Compressed) {
        Fields[FieldCount++] = (xhttpfield){XRT_STR_LITERAL("Content-Encoding"), XRT_STR_LITERAL("gzip")};
        Fields[FieldCount++] = (xhttpfield){XRT_STR_LITERAL("Vary"), XRT_STR_LITERAL("Accept-Encoding")};
    }
    Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("X-Content-Type-Options"), XRT_STR_LITERAL("nosniff") };
    Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("Referrer-Policy"), XRT_STR_LITERAL("no-referrer") };
    Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("X-Request-Id"), xrtStrView(pContext->RequestId) };
    if ( !pContext->UntrustedOrigin && MdoApiWriteToken(WriteToken) ) Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("X-Mdo-Write-Token"), xrtStrView(WriteToken) };
    if ( Allow != NULL ) {
        Fields[FieldCount++] = (xhttpfield){
            XRT_STR_LITERAL("Allow"), xrtStrView(Allow) };
    }
    if ( EntityTag != NULL ) {
        Fields[FieldCount++] = (xhttpfield){
            XRT_STR_LITERAL("ETag"), xrtStrView(EntityTag) };
    }
    if ( ContentDisposition != NULL ) {
        Fields[FieldCount++] = (xhttpfield){
            XRT_STR_LITERAL("Content-Disposition"),
            xrtStrView(ContentDisposition) };
    }
    if ( pContext->CloseResponse ) Fields[FieldCount++] = (xhttpfield){
        XRT_STR_LITERAL("Connection"), XRT_STR_LITERAL("close") };
    Reason = xrtHttpStatusText(Status);
    if ( !xrtHttp1ResponseWrite(XHTTP_VERSION_1_1, Status, Reason,
            Fields, FieldCount, Head, sizeof(Head), &HeadSize) ||
         !MdoApiConnectionSend(pContext, Head, HeadSize) ) {
        xrtFree(Compressed); return false;
    }
    if ( BodySize != 0u &&
         pContext->Request->head->MethodCode != XHTTP_METHOD_HEAD ) {
        bool Ok = MdoApiConnectionSend(pContext, pBody, BodySize);
        xrtFree(Compressed); return Ok;
    }
    xrtFree(Compressed);
    return true;
}

bool MdoApiReplyAccountHtml(MdoApiContext* Context, uint16 Status, cstr Html)
{
    return MdoApiReplyRaw(Context, Status, Html, strlen(Html), NULL, NULL,
        "text/html; charset=utf-8", NULL);
}

bool MdoApiReplyJsonBytes(MdoApiContext* Context, uint16 Status, const char* Json, size_t Size)
{
    return MdoApiReplyRaw(Context, Status, Json, Size, NULL, NULL, NULL, NULL);
}

static bool MdoApiEnvelopeBase(xvalue* pEnvelope, MdoApiContext* pContext,
    bool Ok)
{
    return pEnvelope != NULL && pContext != NULL &&
        xrtValueObjectSetNew(pEnvelope, XRT_STR_LITERAL("schema_version"),
            xrtValueUInt(MDO_API_SCHEMA_VERSION)) &&
        xrtValueObjectSetNew(pEnvelope, XRT_STR_LITERAL("ok"),
            xrtValueBool(Ok)) &&
        xrtValueObjectSetNew(pEnvelope, XRT_STR_LITERAL("request_id"),
            xrtValueString(xrtStrView(pContext->RequestId)));
}

static bool MdoApiReplySerializationFailure(MdoApiContext* pContext,
    uint16 Status)
{
    char Body[384];
    int Count = snprintf(Body, sizeof(Body),
        "{\"schema_version\":1,\"ok\":false,\"request_id\":\"%s\","
        "\"error\":{\"code\":\"serialization_failed\","
        "\"message\":\"Response serialization failed\"}}",
        pContext != NULL ? pContext->RequestId : "unavailable");

    if ( Count < 0 || (size_t)Count >= sizeof(Body) ) return false;
    return MdoApiReplyRaw(pContext, Status, Body, (size_t)Count, NULL, NULL,
        NULL, NULL);
}

static bool MdoApiReplyValue(MdoApiContext* pContext, uint16 Status,
    xvalue* pEnvelope, cstr Allow, cstr EntityTag, size_t MaxBytes)
{
    str Json;
    size_t JsonSize = 0u;
    bool Result;

    if ( pEnvelope == NULL )
        return MdoApiReplySerializationFailure(pContext, 500u);
    Json = xrtJsonStringify(pEnvelope, false, &JsonSize);
    xrtValueRelease(pEnvelope);
    /* Community source downloads are bounded separately from ordinary API
     * envelopes; all other routes retain their existing small response cap. */
    size_t Limit = xrtStrEqual(pContext->Target.Path,xrtStrView("/api/v1/ecosystem"))
        ? 100u * 1024u * 1024u + 65536u : MDO_API_RESPONSE_MAX_BYTES;
    if (MdoApiConversationPath(pContext->Target.Path)) Limit = MDO_API_CONVERSATION_RESPONSE_MAX_BYTES;
    if(pContext->Target.Path.Size>25u && !memcmp(pContext->Target.Path.Data,"/api/v1/extensions/",19u) &&
       !memcmp(pContext->Target.Path.Data+pContext->Target.Path.Size-5u,"/plan",5u))Limit=4u*1024u*1024u;
    if(pContext->Target.Path.Size>=20u&&!memcmp(pContext->Target.Path.Data,"/api/v1/application/",20u))Limit=6u*1024u*1024u;
    /* Skill documents can contain 128 KiB of text; JSON escaping needs extra room. */
    if((pContext->Target.Path.Size>=14u&&!memcmp(pContext->Target.Path.Data,"/api/v1/skills",14u))||
        (pContext->Target.Path.Size>=25u&&!memcmp(pContext->Target.Path.Data,"/api/v1/extensions/skills",25u)))Limit=1024u*1024u;
    if ( MaxBytes ) Limit = MaxBytes;
    if ( Json == NULL || JsonSize > Limit ) {
        xrtFree(Json);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    /* The synchronous stream can reject a single large write after the 200
     * header is already queued. Hand off before sending any headers. Negotiate
     * gzip here because the executor must not borrow the request's fields. */
    if ( (MaxBytes || MdoApiConversationPath(pContext->Target.Path)) &&
         JsonSize > MDO_API_RESPONSE_MAX_BYTES && !Allow && !EntityTag &&
         !pContext->ApplicationResponse && !pContext->SendDeadline )
        return MdoApiReplyLargeJsonTake(pContext, Status, Json, JsonSize,
            MdoApiHistoryGzip(pContext, Status, JsonSize));
    Result = MdoApiReplyRaw(pContext, Status, Json, JsonSize, Allow,
        EntityTag, NULL, NULL);
    xrtFree(Json);
    return Result;
}

bool MdoApiReplyDownload(MdoApiContext* pContext, const void* pBody,
    size_t BodySize, cstr ContentDisposition, cstr EntityTag)
{
    if ( pBody == NULL || BodySize == 0u ||
         BodySize > MDO_API_DOWNLOAD_MAX_BYTES ||
         ContentDisposition == NULL || ContentDisposition[0] == '\0' ||
         EntityTag == NULL || EntityTag[0] == '\0' ) return false;
    return MdoApiReplyRaw(pContext, 200u, pBody, BodySize, NULL, EntityTag,
        "application/octet-stream", ContentDisposition);
}

bool MdoApiReplyImage(MdoApiContext* pContext, const void* pBody,
    size_t BodySize, cstr ContentType)
{
    if ( pBody == NULL || BodySize == 0u ||
         BodySize > MDO_API_IMAGE_MAX_BYTES || ContentType == NULL )
        return false;
    return MdoApiReplyRaw(pContext, 200u, pBody, BodySize, NULL, NULL,
        ContentType, NULL);
}

bool MdoApiReplyBackupDownload(MdoApiContext* Context, const void* Body,
    size_t Bytes, cstr Disposition, cstr EntityTag)
{
    if ( Context == NULL || Context->SendDeadline == 0u ||
         !Context->CloseResponse || Body == NULL || Bytes == 0u ||
         Bytes > MDO_SESSION_BACKUP_MAX_DOCUMENT_BYTES ||
         Disposition == NULL || EntityTag == NULL ) return false;
    return MdoApiReplyRaw(Context, 200u, Body, Bytes, NULL, EntityTag,
        "application/json; charset=utf-8", Disposition);
}

bool MdoApiReplySuccessTakeBounded(MdoApiContext* pContext, uint16 Status,
    xvalue* pData, cstr Allow, size_t MaxBytes)
{
    xvalue* Envelope = xrtValueObject();

    if ( pData == NULL || Envelope == NULL ||
         !MdoApiEnvelopeBase(Envelope, pContext, true) ) {
        xrtValueRelease(pData);
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    if ( !xrtValueObjectSetNew(Envelope, XRT_STR_LITERAL("data"), pData) ) {
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    return MdoApiReplyValue(pContext, Status, Envelope, Allow, NULL, MaxBytes);
}

bool MdoApiReplySuccessTake(MdoApiContext* pContext, uint16 Status,
    xvalue* pData, cstr Allow)
{
    return MdoApiReplySuccessTakeBounded(pContext, Status, pData, Allow, 0u);
}

/* Private ticket reply: transfer, serialize once, then clear both the value
 * and JSON buffer. No shared snapshot/scalar may be passed to this function. */
bool MdoApiReplySecretSuccessTake(MdoApiContext* Context, xvalue* Data)
{
    xvalue* envelope = xrtValueObject(); size_t size = 0u; char* json = NULL;
    if (!Data || !envelope || !MdoApiEnvelopeBase(envelope,Context,true)) {
        MdoAccountSecretValueRelease(Data); xrtValueRelease(envelope);
        return MdoApiReplySerializationFailure(Context,500u);
    }
    if (xrtValueObjectSetNew(envelope,XRT_STR_LITERAL("data"),Data)) json = xrtJsonStringify(envelope,false,&size);
    MdoAccountSecretValueRelease(envelope);
    bool ok = json && size <= MDO_API_RESPONSE_MAX_BYTES ?
        MdoApiReplyRaw(Context,200u,json,size,NULL,NULL,NULL,NULL) : MdoApiReplySerializationFailure(Context,500u);
    if (json) xrtSecureZero(json,size);
    xrtFree(json); return ok;
}

bool MdoApiReplySuccessTakeEntityTag(MdoApiContext* pContext, uint16 Status,
    xvalue* pData, cstr EntityTag)
{
    xvalue* Envelope = xrtValueObject();
    if ( pData == NULL || EntityTag == NULL || EntityTag[0] == '\0' ||
         Envelope == NULL || !MdoApiEnvelopeBase(Envelope, pContext, true) ) {
        xrtValueRelease(pData);
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    if ( !xrtValueObjectSetNew(Envelope, XRT_STR_LITERAL("data"), pData) ) {
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    return MdoApiReplyValue(pContext, Status, Envelope, NULL, EntityTag, 0u);
}

bool MdoApiReplySuccessTakeRevision(MdoApiContext* pContext, uint16 Status,
    xvalue* pData, uint64 Revision)
{
    char EntityTag[64];
    int Count = snprintf(EntityTag, sizeof(EntityTag),
        "\"mdo-config-%llu\"", (unsigned long long)Revision);

    if ( Count <= 0 || (size_t)Count >= sizeof(EntityTag) ) {
        xrtValueRelease(pData);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    return MdoApiReplySuccessTakeEntityTag(pContext, Status, pData,
        EntityTag);
}

static bool MdoApiReplyErrorImpl(MdoApiContext* pContext, uint16 Status, cstr Code,
    cstr Message, cstr Allow, xvalue* Details)
{
    xvalue* Envelope = xrtValueObject();
    xvalue* Error = xrtValueObject();

    if ( Error == NULL || Envelope == NULL ||
         !xrtValueObjectSetNew(Error, XRT_STR_LITERAL("code"),
            xrtValueString(xrtStrView(Code != NULL ? Code : "internal_error"))) ||
         !xrtValueObjectSetNew(Error, XRT_STR_LITERAL("message"),
            xrtValueString(xrtStrView(Message != NULL ? Message :
                "Internal server error"))) ) {
        xrtValueRelease(Details);
        xrtValueRelease(Error);
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    if ( Details != NULL && !xrtValueObjectSetNew(Error, XRT_STR_LITERAL("details"), Details) ) {
        xrtValueRelease(Error);
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    if ( !MdoApiEnvelopeBase(Envelope, pContext, false) ) {
        xrtValueRelease(Error);
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    if ( !xrtValueObjectSetNew(Envelope, XRT_STR_LITERAL("error"), Error) ) {
        xrtValueRelease(Envelope);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    return MdoApiReplyValue(pContext, Status, Envelope, Allow, NULL, 0u);
}

bool MdoApiReplyError(MdoApiContext* Context, uint16 Status, cstr Code,
    cstr Message, cstr Allow)
{
    return MdoApiReplyErrorImpl(Context, Status, Code, Message, Allow, NULL);
}

bool MdoApiReplyErrorDetailsTake(MdoApiContext* Context, uint16 Status,
    cstr Code, cstr Message, xvalue* Details)
{
    return MdoApiReplyErrorImpl(Context, Status, Code, Message, NULL, Details);
}

bool MdoApiReplyOptions(MdoApiContext* pContext, cstr Allow)
{
    xvalue* Data = xrtValueObject();

    if ( Data == NULL ||
         !xrtValueObjectSetNew(Data, XRT_STR_LITERAL("allow"),
            xrtValueString(xrtStrView(Allow != NULL ? Allow : "OPTIONS"))) ) {
        xrtValueRelease(Data);
        return MdoApiReplySerializationFailure(pContext, 500u);
    }
    return MdoApiReplySuccessTake(pContext, 200u, Data, Allow);
}
