static xwork_explore_status xwork__explore_grep_log_line(const xwork_explore_file *File,
                                                         xwork_grep_state *State, const char *Text,
                                                         size_t Size, size_t Line)
{
    if (Size && Text[Size - 1u] == '\r')
        Size--;
    if (memchr(Text, 0, Size) || !xrtUtf8Valid((xstrview){Text, Size}, NULL))
        return XWORK_EXPLORE_IO;
    size_t Begin = 0, End = 0;
    bool Match = false;
    xwork_explore_status Result =
        xwork__explore_line_match(State, Text, Size, &Begin, &End, &Match);
    if (Result != XWORK_EXPLORE_OK || !Match)
        return Result;
    if (++State->iMatches <= State->Offset) return XWORK_EXPLORE_OK;
    if (!xwork__buf_appendf(&State->Retained,"%s:%zu: ",File->sWorkspaceRelative,Line) ||
        !xwork__buf_append(&State->Retained,Text,Size) ||
        !xwork__buf_append_char(&State->Retained,'\n'))
        return XWORK_EXPLORE_OUT_OF_MEMORY;
    if (State->Retained.iLen>State->Agent->iMaxCapturedCommandBytes) {
        State->bScanLimited=true;
        State->bTruncated=true;
        return XWORK_EXPLORE_OK;
    }
    if (Size>XWORK_EXPLORE_LINE_PREVIEW) State->bClippedLine=true;
    if (State->iShown >= State->iMaxResults)
    {
        State->bTruncated = true;
        return XWORK_EXPLORE_OK;
    }
    if (!xwork__buf_appendf(State->pOutput, "%s:%zu: ", File->sWorkspaceRelative, Line) ||
        !xwork__explore_append_preview(State->pOutput, Text, Size, Begin, End) ||
        !xwork__buf_append_char(State->pOutput, '\n'))
        return XWORK_EXPLORE_OUT_OF_MEMORY;
    State->iShown++;
    return XWORK_EXPLORE_OK;
}

/* One streaming path for workspace files and retained logs. Never allocate
 * a file-sized buffer. A skipped giant line must not hide following lines. */
static xwork_explore_status xwork__explore_grep_file(const xwork_explore_file *File,
                                                     xwork_grep_state *State)
{
    if (xwork__explore_binary_extension(File->sWorkspaceRelative))
    {
        ++State->iBinarySkipped;
        return XWORK_EXPLORE_OK;
    }
    xfileoptions Options;
    xrtFileOptionsInit(&Options);
    Options.Flags = XFILE_READ | XFILE_NOFOLLOW;
    xwork_text_reader R = {0};
    R.File = xrtFileOpen(File->sAbsolute,&Options);
    xfileinfo Info;
    if (!R.File || !xrtFileStat(R.File,&Info) || Info.Type!=XFILE_TYPE_FILE)
    {
        if (R.File) xrtClose(R.File);
        return XWORK_EXPLORE_IO;
    }
    size_t Budget = XWORK_EXPLORE_MAX_TOTAL_BYTES-State->iBytesScanned;
    bool Limited = Info.Size>Budget, Skip=false, Binary=false;
    R.Size = Limited ? Budget : Info.Size;
    size_t BeforeRetained=State->Retained.iLen;
    bool Clipped=State->bClippedLine,Truncated=State->bTruncated;
    size_t BeforeSize=State->pOutput->iLen, BeforeShown=State->iShown, BeforeMatches=State->iMatches;
    xwork_buf Line={0};
    size_t LineNumber=0;
    xwork_explore_status Result=XWORK_EXPLORE_OK;
    if (!xwork__text_fill(&R) || !xwork__reader_codec(&R,State->Agent,State->Encoding,State->ResultLogs))
    {
        xrtClose(R.File);
        return XWORK_EXPLORE_IO;
    }
    R.Position=R.At=R.Codec.Bom;
    while (R.Position<R.Size && !State->bScanLimited)
    {
        Result=xwork__explore_scope_status(State->pContext);
        if (Result!=XWORK_EXPLORE_OK) break;
        if (!xwork__text_fill(&R)) { Result=XWORK_EXPLORE_IO;break; }
        const char *P=(const char*)R.Data+R.At;
        size_t N=0;
        if (R.Codec.Unicode==XENCODING_UTF8)
        {
            while (N<R.Count-R.At && P[N]!='\n' && P[N]!='\r') ++N;
            R.Position+=N;
            R.At+=N;
        }
        bool End=false;
        char ScalarBytes[4];
        if (!N)
        {
            uint32 Scalar;
            int Step=xwork__text_next(&R,&Scalar);
            if (Step<0)
            {
                if (Step==-1) Result=XWORK_EXPLORE_IO;
                else if (!Limited || R.Size-R.Position>4u) Binary=true;
                break;
            }
            End=Scalar=='\n';
            if (!End) { N=xrtUtf8Encode(Scalar,ScalarBytes); P=ScalarBytes; }
        }
        if (N>XWORK_EXPLORE_MAX_FILE_BYTES-Line.iLen) Skip=true;
        if (N && !Skip && !xwork__buf_append(&Line,P,N))
        { Result=XWORK_EXPLORE_OUT_OF_MEMORY;break; }
        if (End || (!Limited && R.Position==R.Size))
        {
            ++LineNumber;
            if (Skip) ++State->iOversizedSkipped;
            else
            {
                Result=xwork__explore_grep_log_line(File,State,Line.pData?Line.pData:"",
                                                     Line.iLen,LineNumber);
                if (Result==XWORK_EXPLORE_IO) Binary=true;
                if (Result!=XWORK_EXPLORE_OK) break;
            }
            Skip=false;
            Line.iLen=0;
            if (Line.pData) Line.pData[0]=0;
        }
    }
    State->iBytesScanned+=(size_t)R.Position+(R.Count-R.At);
    if (Binary)
    {
        State->Retained.iLen=BeforeRetained;
        if (State->Retained.pData) State->Retained.pData[BeforeRetained]=0;
        State->bClippedLine=Clipped;
        State->bTruncated=Truncated;
        State->pOutput->iLen=BeforeSize;
        if (State->pOutput->pData) State->pOutput->pData[BeforeSize]=0;
        State->iShown=BeforeShown;
        State->iMatches=BeforeMatches;
        ++State->iBinarySkipped;
        Result=XWORK_EXPLORE_OK;
    }
    else if (Limited && Result==XWORK_EXPLORE_OK)
    {
        State->bScanLimited=true;
        Result=XWORK_EXPLORE_LIMIT;
    }
    if (!Binary && Result==XWORK_EXPLORE_OK) xwork__codec_cache(&R,true);
    xwork__buf_unit(&Line);
    if (!xrtClose(R.File) && Result==XWORK_EXPLORE_OK) Result=XWORK_EXPLORE_IO;
    return Result;
}
