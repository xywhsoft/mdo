/* Inspect decoded text in fixed-size blocks, independent of the network
 * chunk boundaries. One serial xllm event stream owns this state until the
 * attempt drains. Never treat repetitive tool arguments as a stuck model. */
#define MDO_REPEAT_BLOCK 8192u
typedef struct MdoRepeatBlock {
    char Bytes[MDO_REPEAT_BLOCK];
    uint16 Prefix[MDO_REPEAT_BLOCK];
    size_t Used;
    int Kind;
} MdoRepeatBlock;

static bool MdoRepeatingDraft(MdoRepeatBlock* Block, const xllm_event* Event)
{
    if (!Block) return false;
    if (Event->eKind == XLLM_EVENT_TOOL_CALL_DELTA) Block->Used = 0;
    if (Event->eKind != XLLM_EVENT_TEXT_DELTA && Event->eKind != XLLM_EVENT_REASONING_DELTA)
        return false;
    if (Block->Kind != (int)Event->eKind) {
        Block->Used = 0;
        Block->Kind = (int)Event->eKind;
    }
    const char* Bytes = Event->as.tText.sData;
    size_t Left = Event->as.tText.iLen;
    while (Bytes && Left) {
        size_t Room = sizeof(Block->Bytes) - Block->Used;
        size_t Take = Left < Room ? Left : Room;
        memcpy(Block->Bytes + Block->Used, Bytes, Take);
        Block->Used += Take;
        Bytes += Take;
        Left -= Take;
        if (Block->Used < sizeof(Block->Bytes)) break;
        /* The longest matching prefix/suffix yields the shortest exact
         * period, even when the block starts or ends inside a phrase. */
        Block->Prefix[0] = 0;
        size_t Match = 0;
        for (size_t i = 1; i < Block->Used; ++i) {
            while (Match && Block->Bytes[Match] != Block->Bytes[i])
                Match = Block->Prefix[Match - 1u];
            if (Block->Bytes[Match] == Block->Bytes[i]) ++Match;
            Block->Prefix[i] = (uint16)Match;
        }
        Block->Used = 0;
        if (sizeof(Block->Bytes) - Match <= sizeof(Block->Bytes) / 8u) return true;
    }
    return false;
}
