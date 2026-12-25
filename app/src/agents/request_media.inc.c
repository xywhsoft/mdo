#define MDO_TOOL_IMAGE_READER "read_tool_image"

static bool MdoAgentsInvalidPngHeader(const xllm_part* Part)
{
    /* Inline tool PNGs may have passed a signature-only file type check.
     * PNG begins with a 13-byte IHDR and nonzero 31-bit big-endian dimensions.
     * Check the fixed header without decoding the image on every turn. */
    static const unsigned char Header[] = "\x89PNG\r\n\x1a\n\0\0\0\rIHDR";
    if ( !Part->sMediaType || strcmp(Part->sMediaType, "image/png") ||
         (Part->sSourceUrl && Part->sSourceUrl[0]) ) return false;
    const unsigned char* Bytes = Part->pData;
    return !Bytes || Part->iDataSize < 33u || memcmp(Bytes, Header, sizeof(Header) - 1u) ||
        (Bytes[16] & 0x80u) || (Bytes[20] & 0x80u) ||
        !(Bytes[16] | Bytes[17] | Bytes[18] | Bytes[19]) ||
        !(Bytes[20] | Bytes[21] | Bytes[22] | Bytes[23]);
}

static bool MdoAgentsToolImageReference(const xllm_part* Part, char Reference[65])
{
    static const char Hex[] = "0123456789abcdef";
    uint8 Digest[32];
    if ( Part->eKind != XLLM_PART_IMAGE || !Part->pData || !Part->iDataSize ||
         !Part->sMediaType || MdoAgentsInvalidPngHeader(Part) ||
         !xrtSha256(Part->pData, Part->iDataSize, Digest) ) return false;
    for ( size_t i = 0u; i < sizeof(Digest); ++i ) {
        Reference[i * 2u] = Hex[Digest[i] >> 4u];
        Reference[i * 2u + 1u] = Hex[Digest[i] & 15u];
    }
    Reference[64] = '\0';
    return true;
}

static xwork_result MdoAgentsReadToolImage(void* Data, const xwork_tool_context* Context,
    const char* Arguments, xwork_tool_output* Output, xwork_error* Error)
{
    MdoAgentOwner* Owner = Data;
    const xllm_session* Ledger = NULL;
    bool Vision = false;
    char Reference[65];
    xvalue* Input = xrtJsonParse(xrtStrView(Arguments));
    cstr Text = MdoAgentConfigText(Input, "reference");
    bool Valid = Text && strlen(Text) == 64u && strspn(Text, "0123456789abcdef") == 64u;
    if ( Valid ) memcpy(Reference, Text, sizeof(Reference));
    xrtValueRelease(Input);
    const char* Failure = "Supply the 64-character reference from an earlier tool image.";
    if ( Valid ) {
        /* The current batch is committed after its tool callbacks finish.
         * Look up only the calling Agent's ledger. */
        xrtMutexLock(Owner->InstanceLock);
        for ( MdoAgentInstance* Instance = Owner->Instances; Instance; Instance = Instance->Next ) {
            if ( Instance->Agent == Context->pAgent ) {
                Ledger = Instance->Ledger;
                Vision = (Instance->Model.Info.Capabilities & XLLM_CAP_IMAGE_IN) != 0u;
                break;
            }
        }
        xrtMutexUnlock(Owner->InstanceLock);
        Failure = Ledger && !Vision ? "The selected model cannot view images." :
            "That tool image is unavailable in this conversation.";
        size_t Count = Ledger && Vision ? xllmSessionEntryCount(Ledger) : 0u;
        while ( Count ) {
            if ( Context->pCancel && xrtCancelRequested(Context->pCancel) )
                return XWORK_RESULT_CANCELLED;
            if ( MdoDeadlineExpired(Context->uDeadline) ) return XWORK_RESULT_TIMEOUT;
            xllm_session_entry_view Entry = {.iSize = sizeof(Entry)};
            if ( !xllmSessionEntryAt(Ledger, --Count, &Entry) ) break;
            const xllm_message* Message = Entry.pMessage;
            if ( !Message || Message->eRole != XLLM_ROLE_TOOL ) continue;
            for ( size_t i = 0u; i < Message->iPartCount; ++i ) {
                const xllm_part* Part = &Message->pParts[i];
                char Candidate[65];
                if ( !MdoAgentsToolImageReference(Part, Candidate) ||
                     strcmp(Reference, Candidate) ) continue;
                if ( xworkToolOutputSet(Output, true, "Retrieved the archived tool image.") &&
                     xworkToolOutputSetImage(Output, Part->pData, Part->iDataSize, Part->sMediaType) )
                    return XWORK_RESULT_OK;
                goto oom;
            }
        }
    }
    if ( xworkToolOutputSet(Output, false, Failure) ) return XWORK_RESULT_OK;
oom:
    MdoAgentsError(Error, XWORK_ERROR_OUT_OF_MEMORY, "cannot prepare the archived tool image");
    return XWORK_RESULT_ERROR;
}

static bool MdoAgentsRegisterToolImageReader(MdoAgentOwner* Owner, xwork_agent* Agent,
    xwork_error* Error)
{
    xwork_tool_definition Tool = {0};
    Tool.sName = MDO_TOOL_IMAGE_READER;
    Tool.sDescription = "Read an earlier tool image by its reference in this conversation "
        "when the image itself is needed again. Requires a vision model.";
    Tool.sParametersJson = "{\"type\":\"object\",\"properties\":{\"reference\":{\"type\":\"string\"}},"
        "\"required\":[\"reference\"],\"additionalProperties\":false}";
    Tool.sSource = "mdo-conversation";
    Tool.bStrict = true;
    Tool.uEffects = XWORK_TOOL_EFFECT_READ;
    Tool.pUserData = Owner;
    Tool.OnExecute = MdoAgentsReadToolImage;
    return xworkAgentRegisterTool(Agent, &Tool, Error);
}
