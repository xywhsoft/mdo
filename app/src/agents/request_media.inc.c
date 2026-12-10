/* The wire view ages tool images without changing the durable ledger. */
#define MDO_TOOL_IMAGE_READER "read_tool_image"

static bool MdoAgentsMessageHasImage(const xllm_message* Message)
{
    size_t i;
    for ( i = 0u; i < Message->iPartCount; ++i )
        if ( Message->pParts[i].eKind == XLLM_PART_IMAGE ) return true;
    return false;
}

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

static bool MdoAgentsOmitToolImage(const xllm_part* Part, bool Vision, bool Recent)
{
    return Part->eKind == XLLM_PART_IMAGE &&
        (!Recent || !Vision || MdoAgentsInvalidPngHeader(Part));
}

static bool MdoAgentsToolImagesNeedProjection(const xllm_message* Message, bool Vision, bool Recent)
{
    if ( Message->eRole != XLLM_ROLE_TOOL ) return false;
    for ( size_t i = 0u; i < Message->iPartCount; ++i )
        if ( MdoAgentsOmitToolImage(&Message->pParts[i], Vision, Recent) ) return true;
    return false;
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

static bool MdoAgentsProjectToolImages(const xllm_message* Source,
    bool Vision, bool Recent, bool CanRead, xllm_message* Target)
{
    size_t i;
    xllm_part Part;
    char Notice[1024];
    char* Plain;
    size_t Bytes = 1u, Offset = 0u;
    xllmMessageInit(Target, Source->eRole);
    if ( Source->sReasoningContent &&
         !xllmMessageSetReasoning(Target, Source->sReasoningContent) ) goto fail;
    if ( Source->sToolCallId &&
         !xllmMessageSetToolCallId(Target, Source->sToolCallId) ) goto fail;
    if ( Source->sNative &&
         !xllmMessageSetNative(Target, Source->sNative) ) goto fail;
    for ( i = 0u; i < Source->iToolCallCount; ++i ) {
        const xllm_tool_call* Call = &Source->pToolCalls[i];
        if ( !xllmMessageAddToolCall(Target, Call->sId, Call->sName,
                Call->sArgumentsJson) ) goto fail;
    }
    for ( i = 0u; i < Source->iPartCount; ++i ) {
        const xllm_part* Original = &Source->pParts[i];
        if ( !MdoAgentsOmitToolImage(Original, Vision, Recent) ) {
            if ( !xllmMessageAddPart(Target, Original) ) goto fail;
            continue;
        }
        if ( !Recent ) {
            char Reference[65];
            if ( MdoAgentsToolImageReference(Original, Reference) ) {
                snprintf(Notice, sizeof(Notice),
                    "[Earlier tool image omitted. Reference: %s.%s]",
                    Reference, CanRead ? " Use read_tool_image with this reference if needed." : "");
            } else {
                snprintf(Notice, sizeof(Notice), "%s", "[Earlier tool image omitted.]");
            }
        } else if ( Vision ) {
            snprintf(Notice, sizeof(Notice), "%s",
                "[Tool returned a PNG with an invalid header. It could not be sent to the model. "
                "Do not infer its visual contents; use source text or a valid copy of the image.]");
        } else {
            snprintf(Notice, sizeof(Notice),
                "[Tool returned an image (%s, %zu bytes). "
                "This model cannot view images. The original image is saved in "
                "the conversation. Do not infer its visual contents; read source "
                "text or use a model with image input when needed.]",
                Original->sMediaType ? Original->sMediaType : "unknown type",
                Original->iDataSize);
        }
        xllmPartInit(&Part, XLLM_PART_TEXT);
        if ( !xllmPartSetText(&Part, Notice) ||
             !xllmMessageAddPart(Target, &Part) ) {
            xllmPartUnit(&Part);
            goto fail;
        }
        xllmPartUnit(&Part);
        if ( Recent && Original->sSourceUrl && strncmp(Original->sSourceUrl, "data:", 5u) ) {
            xllmPartInit(&Part, XLLM_PART_TEXT);
            if ( !xllmPartSetText(&Part, Original->sSourceUrl) ||
                 !xllmMessageAddPart(Target, &Part) ) {
                xllmPartUnit(&Part);
                goto fail;
            }
            xllmPartUnit(&Part);
        }
    }
    /* Text-only tool results use the ordinary string wire shape, including
     * providers that accept multimodal arrays only for user messages. */
    for ( i = 0u; i < Target->iPartCount; ++i ) {
        size_t Length;
        if ( Target->pParts[i].eKind != XLLM_PART_TEXT ) return true;
        Length = Target->pParts[i].sText ? strlen(Target->pParts[i].sText) : 0u;
        if ( Length >= SIZE_MAX - Bytes ) goto fail;
        Bytes += Length + 1u;
    }
    Plain = (char*)malloc(Bytes);
    if ( Plain == NULL ) goto fail;
    for ( i = 0u; i < Target->iPartCount; ++i ) {
        const char* Text = Target->pParts[i].sText;
        size_t Length = Text ? strlen(Text) : 0u;
        if ( i != 0u ) Plain[Offset++] = '\n';
        if ( Length != 0u ) memcpy(Plain + Offset, Text, Length);
        Offset += Length;
    }
    Plain[Offset] = '\0';
    if ( !xllmMessageSetContent(Target, Plain) ) {
        free(Plain);
        goto fail;
    }
    free(Plain);
    return true;
fail:
    xllmMessageUnit(Target);
    return false;
}

/* Storage owns only the replacement array and transformed messages. View
 * borrows every other request field, including cancellation and hooks. */
static bool MdoAgentsProjectImages(const xllm_request* Request,
    const xllm_model_profile* Profile, xllm_request* Storage,
    xllm_request* View, const xllm_request** Projected, xllm_error* Error)
{
    size_t i;
    const bool Vision = (Profile->uCapabilities & XLLM_CAP_IMAGE_IN) != 0u;
    bool CanRead = false;
    size_t RecentStart = Request->iMessageCount;
    size_t First = Request->iMessageCount;
    xllmRequestInit(Storage);
    *Projected = Request;
    /* A pending tool batch ends the conversation prefix. Once the model
     * advances it with an assistant reply, or the user sends another prompt,
     * the batch is historical. System instructions do not advance it. */
    while ( RecentStart ) {
        xllm_role Role = Request->pMessages[RecentStart - 1u].eRole;
        if ( Role != XLLM_ROLE_TOOL && Role != XLLM_ROLE_SYSTEM ) break;
        --RecentStart;
    }
    if ( Vision && Request->eToolChoice != XLLM_TOOL_CHOICE_NONE &&
         (Request->eToolChoice != XLLM_TOOL_CHOICE_NAMED ||
          (Request->sNamedTool && !strcmp(Request->sNamedTool, MDO_TOOL_IMAGE_READER))) ) {
        for ( i = 0u; i < Request->iToolCount; ++i ) {
            if ( !strcmp(Request->pTools[i].sName, MDO_TOOL_IMAGE_READER) ) {
                CanRead = true;
                break;
            }
        }
    }
    for ( i = 0u; i < Request->iMessageCount; ++i ) {
        const xllm_message* Message = &Request->pMessages[i];
        if ( !Vision && Message->eRole != XLLM_ROLE_TOOL &&
             MdoAgentsMessageHasImage(Message) ) {
            MdoModelProfileErrorInit(Error, "profile_image_unsupported",
                "the selected model cannot view images submitted in the conversation");
            return false;
        }
        if ( First == Request->iMessageCount &&
             MdoAgentsToolImagesNeedProjection(Message, Vision, i >= RecentStart) )
            First = i;
    }
    if ( First == Request->iMessageCount ) return true;
    for ( i = 0u; i < Request->iMessageCount; ++i ) {
        const xllm_message* Message = &Request->pMessages[i];
        bool Recent = i >= RecentStart;
        if ( i == First || (i > First && MdoAgentsToolImagesNeedProjection(Message, Vision, Recent)) ) {
            xllm_message Text;
            bool Added;
            if ( !MdoAgentsProjectToolImages(Message, Vision, Recent, CanRead, &Text) ) goto oom;
            Added = xllmRequestAddMessage(Storage, &Text);
            xllmMessageUnit(&Text);
            if ( !Added ) goto oom;
        } else if ( !xllmRequestAddMessageView(Storage, Message) ) goto oom;
    }
    *View = *Request;
    View->pMessages = Storage->pMessages;
    View->iMessageCount = Storage->iMessageCount;
    View->iMessageCap = Storage->iMessageCap;
    View->pbMessageBorrowed = Storage->pbMessageBorrowed;
    /* A projected message must never reuse a serialization of its image. */
    View->pStablePrefixOwner = NULL;
    View->uStablePrefixStamp = 0u;
    View->iStableMessages = 0u;
    *Projected = View;
    return true;
oom:
    if ( Error != NULL ) {
        xllmErrorInit(Error);
        Error->eCode = XLLM_ERROR_OUT_OF_MEMORY;
        snprintf(Error->sMessage, sizeof(Error->sMessage), "%s",
            "cannot prepare compatible tool image results");
    }
    return false;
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
